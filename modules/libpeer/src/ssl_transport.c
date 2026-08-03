#ifndef DISABLE_PEER_SIGNALING
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/debug.h"
#include "mbedtls/entropy.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#include <sys/select.h>
#include "config.h"
#include "ports.h"
#include "ssl_transport.h"
#include "utils.h"

#define SSL_HANDSHAKE_MAX_ATTEMPTS 100
#define SSL_WRITE_MAX_ATTEMPTS 1000
#define SSL_WRITE_RETRY_DELAY_MS 1

static int ssl_transport_mbedtls_recv_timeout(void* ctx, unsigned char* buf, size_t len, uint32_t timeout) {
  int ret;
  fd_set read_fds;
  struct timeval tv;
  tv.tv_sec = timeout / 1000;
  tv.tv_usec = (timeout % 1000) * 1000;

  FD_ZERO(&read_fds);
  FD_SET(((TcpSocket*)ctx)->fd, &read_fds);

  ret = select(((TcpSocket*)ctx)->fd + 1, &read_fds, NULL, NULL, &tv);
  if (ret < 0) {
    return MBEDTLS_ERR_NET_RECV_FAILED;
  }
  if (ret == 0) {
    return MBEDTLS_ERR_SSL_TIMEOUT;
  }
  if (!FD_ISSET(((TcpSocket*)ctx)->fd, &read_fds)) {
    return MBEDTLS_ERR_SSL_TIMEOUT;
  }

  ret = tcp_socket_recv((TcpSocket*)ctx, buf, len);
  if (ret < 0) {
    return MBEDTLS_ERR_NET_RECV_FAILED;
  }
  if (ret == 0) {
    LOGE("TLS peer closed the TCP connection during handshake");
  }
  return ret;
}

static int ssl_transport_mbedtls_send(void* ctx, const uint8_t* buf, size_t len) {
  int ret = tcp_socket_send((TcpSocket*)ctx, buf, len);
  if (ret < 0) {
    return MBEDTLS_ERR_NET_SEND_FAILED;
  }
  return ret;
}

int ssl_transport_connect(NetworkContext_t* net_ctx,
                          const char* host,
                          uint16_t port,
                          const char* cacert) {
  const char* pers = "ssl_client";
  int ret;
  int handshake_attempts = 0;
  Address resolved_addr;

  if (net_ctx == NULL || host == NULL || host[0] == '\0' || port == 0 || cacert == NULL || cacert[0] == '\0') {
    LOGE("Invalid TLS connection parameters");
    return -1;
  }

  /* A context must be disconnected before it is reused. */
  memset(net_ctx, 0, sizeof(*net_ctx));
  net_ctx->tcp_socket.fd = -1;
  mbedtls_ssl_init(&net_ctx->ssl);
  mbedtls_ssl_config_init(&net_ctx->conf);
  mbedtls_x509_crt_init(&net_ctx->cacert);
  mbedtls_ctr_drbg_init(&net_ctx->ctr_drbg);
  mbedtls_entropy_init(&net_ctx->entropy);
  net_ctx->initialized = 1;

  if ((ret = mbedtls_ctr_drbg_seed(&net_ctx->ctr_drbg, mbedtls_entropy_func, &net_ctx->entropy,
                                   (const unsigned char*)pers, strlen(pers))) != 0) {
    LOGE("ssl random seed error: -0x%x", (unsigned int)-ret);
    goto fail;
  }

  if ((ret = mbedtls_x509_crt_parse(&net_ctx->cacert, (const unsigned char*)cacert,
                                    strlen(cacert) + 1)) != 0) {
    LOGE("ssl CA parse error: -0x%x", (unsigned int)-ret);
    goto fail;
  }

  if ((ret = mbedtls_ssl_config_defaults(&net_ctx->conf,
                                         MBEDTLS_SSL_IS_CLIENT,
                                         MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT)) != 0) {
    LOGE("ssl config error: -0x%x", (unsigned int)-ret);
    goto fail;
  }

  /* The signaling broker requires TLS 1.2; do not offer legacy TLS versions. */
  mbedtls_ssl_conf_min_version(&net_ctx->conf,
                               MBEDTLS_SSL_MAJOR_VERSION_3,
                               MBEDTLS_SSL_MINOR_VERSION_3);
  mbedtls_ssl_conf_max_version(&net_ctx->conf,
                               MBEDTLS_SSL_MAJOR_VERSION_3,
                               MBEDTLS_SSL_MINOR_VERSION_3);
  mbedtls_ssl_conf_authmode(&net_ctx->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
  mbedtls_ssl_conf_ca_chain(&net_ctx->conf, &net_ctx->cacert, NULL);
  mbedtls_ssl_conf_rng(&net_ctx->conf, mbedtls_ctr_drbg_random, &net_ctx->ctr_drbg);
  mbedtls_ssl_conf_read_timeout(&net_ctx->conf, CONFIG_TLS_READ_TIMEOUT);

  if ((ret = mbedtls_ssl_setup(&net_ctx->ssl, &net_ctx->conf)) != 0) {
    LOGE("ssl setup error: -0x%x", (unsigned int)-ret);
    goto fail;
  }

  if ((ret = mbedtls_ssl_set_hostname(&net_ctx->ssl, host)) != 0) {
    LOGE("ssl set hostname error: -0x%x", (unsigned int)-ret);
    goto fail;
  }

  memset(&resolved_addr, 0, sizeof(resolved_addr));
  if (tcp_socket_open(&net_ctx->tcp_socket, AF_INET) < 0) {
    goto fail;
  }
  net_ctx->tcp_open = 1;

  if (ports_resolve_addr(host, &resolved_addr) < 0) {
    LOGE("Failed to resolve %s", host);
    goto fail;
  }
  addr_set_port(&resolved_addr, port);
  if (tcp_socket_connect(&net_ctx->tcp_socket, &resolved_addr) < 0) {
    goto fail;
  }

  mbedtls_ssl_set_bio(&net_ctx->ssl, &net_ctx->tcp_socket,
                      ssl_transport_mbedtls_send, NULL, ssl_transport_mbedtls_recv_timeout);

  LOGI("start to handshake");
  /* A short CONFIG_TLS_READ_TIMEOUT keeps signaling polls cheap, so a
   * single read timeout during the handshake is retryable, not fatal. */
  while ((ret = mbedtls_ssl_handshake(&net_ctx->ssl)) != 0) {
    if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE &&
        ret != MBEDTLS_ERR_SSL_TIMEOUT) {
      uint32_t verify_flags = mbedtls_ssl_get_verify_result(&net_ctx->ssl);

      if (verify_flags != 0) {
        char verify_info[256];

        memset(verify_info, 0, sizeof(verify_info));
        mbedtls_x509_crt_verify_info(verify_info, sizeof(verify_info),
                                     "", verify_flags);
        LOGE("ssl verify flags: 0x%08x: %s", (unsigned int)verify_flags,
             verify_info);
      }
      LOGE("ssl handshake error: -0x%x", (unsigned int)-ret);
      goto fail;
    }
    if (++handshake_attempts >= SSL_HANDSHAKE_MAX_ATTEMPTS) {
      LOGE("ssl handshake retry limit reached");
      goto fail;
    }
  }

  LOGI("handshake success");
  return 0;

fail:
  ssl_transport_disconnect(net_ctx);
  return -1;
}

void ssl_transport_disconnect(NetworkContext_t* net_ctx) {
  if (net_ctx == NULL || !net_ctx->initialized) {
    return;
  }

  if (net_ctx->tcp_open) {
    tcp_socket_close(&net_ctx->tcp_socket);
    net_ctx->tcp_open = 0;
  }
  mbedtls_ssl_free(&net_ctx->ssl);
  mbedtls_ssl_config_free(&net_ctx->conf);
  mbedtls_x509_crt_free(&net_ctx->cacert);
  mbedtls_ctr_drbg_free(&net_ctx->ctr_drbg);
  mbedtls_entropy_free(&net_ctx->entropy);
  net_ctx->initialized = 0;
}

int32_t ssl_transport_recv(NetworkContext_t* net_ctx, void* buf, size_t len) {
  int32_t ret;

  if (net_ctx == NULL || buf == NULL || len == 0) {
    return -1;
  }

  ret = mbedtls_ssl_read(&net_ctx->ssl, buf, len);
  if (ret == MBEDTLS_ERR_SSL_TIMEOUT ||
      ret == MBEDTLS_ERR_SSL_WANT_READ ||
      ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
    /* coreMQTT uses zero to represent a non-fatal polling timeout. */
    return 0;
  }
  return ret;
}

int32_t ssl_transport_send(NetworkContext_t* net_ctx, const void* buf, size_t len) {
  int ret;
  int retry_count = 0;

  if (net_ctx == NULL || buf == NULL || len == 0) {
    return -1;
  }

  while ((ret = mbedtls_ssl_write(&net_ctx->ssl, buf, len)) <= 0) {
    if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
      LOGE("ssl write error: -0x%x", (unsigned int)-ret);
      return -1;
    }

    if (++retry_count >= SSL_WRITE_MAX_ATTEMPTS) {
      LOGE("ssl write retry limit reached: -0x%x", (unsigned int)-ret);
      return -1;
    }
    ports_sleep_ms(SSL_WRITE_RETRY_DELAY_MS);
  }

  return ret;
}
#endif  // DISABLE_PEER_SIGNALING
