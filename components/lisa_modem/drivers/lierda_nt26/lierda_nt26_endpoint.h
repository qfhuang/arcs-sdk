/**
 * @file lierda_nt26_endpoint.h
 * @brief Private LIERDA_NT26 endpoint context and endpoint operations
 */

#ifndef LISA_MODEM_DRIVERS_LIERDA_NT26_ENDPOINT_H
#define LISA_MODEM_DRIVERS_LIERDA_NT26_ENDPOINT_H

#include "at_client.h"
#include "FreeRTOS.h"
#include "event_groups.h"
#include "semphr.h"
#include "ring_buffer.h"
#include "drivers/common/modem_endpoint_runtime.h"
#include "core/modem_bits.h"
#include "core/modem_driver_ops.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LIERDA_NT26_MAX_ENDPOINTS              6
#define LIERDA_NT26_CONNECT_TIMEOUT_MS         150000U
#define LIERDA_NT26_SEND_TIMEOUT_MS            5000U
#define LIERDA_NT26_DEFAULT_RECV_TIMEOUT_MS    1500U
#define LIERDA_NT26_QIRD_TCP_CHUNK_SIZE        1500U
#define LIERDA_NT26_QIRD_HEX_BUFFER_SIZE       ((LIERDA_NT26_QIRD_TCP_CHUNK_SIZE * 2U) + 16U)
#define LIERDA_NT26_ENDPOINT_RECV_BUFFER_SIZE  (1024U * 16U)
#define LIERDA_NT26_DEFAULT_UDP_LOCAL_PORT     40000U
#define LIERDA_NT26_DATA_FORMAT_TEXT           0
#define LIERDA_NT26_DATA_FORMAT_HEX            1

#ifndef LIERDA_NT26_SEND_DATA_FORMAT
#define LIERDA_NT26_SEND_DATA_FORMAT           LIERDA_NT26_DATA_FORMAT_TEXT
#endif

#ifndef LIERDA_NT26_RECV_DATA_FORMAT
#define LIERDA_NT26_RECV_DATA_FORMAT           LIERDA_NT26_DATA_FORMAT_TEXT
#endif

#if (LIERDA_NT26_SEND_DATA_FORMAT != LIERDA_NT26_DATA_FORMAT_TEXT) && \
    (LIERDA_NT26_SEND_DATA_FORMAT != LIERDA_NT26_DATA_FORMAT_HEX)
#error "Unsupported LIERDA_NT26_SEND_DATA_FORMAT"
#endif

#if (LIERDA_NT26_RECV_DATA_FORMAT != LIERDA_NT26_DATA_FORMAT_TEXT) && \
    (LIERDA_NT26_RECV_DATA_FORMAT != LIERDA_NT26_DATA_FORMAT_HEX)
#error "Unsupported LIERDA_NT26_RECV_DATA_FORMAT"
#endif

#ifndef LIERDA_NT26_DEFAULT_PULL_TIMEOUT_MS
#if LIERDA_NT26_RECV_DATA_FORMAT == LIERDA_NT26_DATA_FORMAT_HEX
#define LIERDA_NT26_DEFAULT_PULL_TIMEOUT_MS    120U
#else
#define LIERDA_NT26_DEFAULT_PULL_TIMEOUT_MS    50U
#endif
#endif

#define LIERDA_NT26_STRINGIFY_VALUE(x)          #x
#define LIERDA_NT26_STRINGIFY(x)                LIERDA_NT26_STRINGIFY_VALUE(x)
#define LIERDA_NT26_QICFG_DATAFORMAT_CMD       "AT+QICFG=\"dataformat\"," \
                                           LIERDA_NT26_STRINGIFY(LIERDA_NT26_SEND_DATA_FORMAT) "," \
                                           LIERDA_NT26_STRINGIFY(LIERDA_NT26_RECV_DATA_FORMAT)
#define LIERDA_NT26_QICFG_DATAFORMAT_EXPECT    "\"dataformat\"," \
                                           LIERDA_NT26_STRINGIFY(LIERDA_NT26_SEND_DATA_FORMAT) "," \
                                           LIERDA_NT26_STRINGIFY(LIERDA_NT26_RECV_DATA_FORMAT)

typedef struct lierda_nt26_endpoint_ctx lierda_nt26_endpoint_ctx_t;

typedef struct {
    bool valid;
    modem_addr_t addr;
} lierda_nt26_udp_peer_t;

typedef struct {
    bool valid;
    size_t data_len;
    lierda_nt26_udp_peer_t source;
} lierda_nt26_qird_result_t;

typedef struct lierda_nt26_endpoint {
    int id;
    int protocol;
    bool in_use;
    bool connected;
    bool instance_active;
    bool initialized;
    bool blocking;
    bool is_tls;
    bool data_pending;
    int last_error;
    int last_qisend_status;
    uint32_t send_timeout_ms;
    uint32_t recv_timeout_ms;
    uint32_t pull_timeout_ms;
    uint32_t generation;
    int public_sockfd;
    uint16_t local_port;
    lierda_nt26_udp_peer_t udp_peer;
    lierda_nt26_udp_peer_t udp_last_source;
    lierda_nt26_qird_result_t pending_qird;

    at_client_t *client;
    lierda_nt26_endpoint_ctx_t *ctx;
    SemaphoreHandle_t data_sem;

    struct ring_buf ring_buf;
    uint8_t recv_buffer_data[LIERDA_NT26_ENDPOINT_RECV_BUFFER_SIZE];
    modem_endpoint_runtime_t runtime;
} lierda_nt26_endpoint_t;

lierda_nt26_endpoint_ctx_t *lierda_nt26_endpoint_create(at_client_t *client);
bool lierda_nt26_endpoint_init(lierda_nt26_endpoint_ctx_t *ctx);
void lierda_nt26_endpoint_shutdown(lierda_nt26_endpoint_ctx_t *ctx);
void lierda_nt26_endpoint_destroy(lierda_nt26_endpoint_ctx_t *ctx);
bool lierda_nt26_endpoint_dns_resolve(lierda_nt26_endpoint_ctx_t *ctx, const char *domain, char *ip_addr, size_t size);
bool lierda_nt26_endpoint_get_imei(lierda_nt26_endpoint_ctx_t *ctx, char *imei, size_t size);
bool lierda_nt26_endpoint_get_iccid(lierda_nt26_endpoint_ctx_t *ctx, char *iccid, size_t size);
bool lierda_nt26_endpoint_get_signal_quality(lierda_nt26_endpoint_ctx_t *ctx, int *rssi, int *ber);

int lierda_nt26_endpoint_open(lierda_nt26_endpoint_ctx_t *ctx, int domain, int protocol);
bool lierda_nt26_endpoint_connect(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id, const char *host, uint16_t port);
int lierda_nt26_endpoint_close(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id);
int lierda_nt26_endpoint_send(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id,
                         const void *data, size_t length, uint32_t timeout_ms,
                         const char *host, uint16_t port);
int lierda_nt26_endpoint_recv(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id,
                         void *buffer, size_t length, uint32_t timeout_ms,
                         modem_addr_t *from);
int lierda_nt26_endpoint_set_timeout(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id,
                                bool is_send, uint32_t timeout_ms);
int lierda_nt26_endpoint_set_nonblock(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id, bool nonblock);
int lierda_nt26_endpoint_set_tls(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id, bool enabled);
const modem_driver_ops_t *lierda_nt26_endpoint_get_ops(void);

#ifdef __cplusplus
}
#endif

#endif
