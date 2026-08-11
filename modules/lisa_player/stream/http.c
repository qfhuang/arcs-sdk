#if (ONLY_OFFLINE == 0)
#include "http.h"
#ifndef BUILD_CSK6
#include <unistd.h>
#endif
#include "player_common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "http_parser.h"
#include <lisa_thread.h>
#ifdef LISA_PLAYER_DECODE_LOG_AUDIO_CACHE
#include <lisa_time.h>
#endif

#if defined(CSK6_PLATFORM)
#include "sockets.h"
#elif defined(ARCS_PLATFORM)
#include "lwip/sockets.h"

#else
#include "netdb.h"
#include <sys/socket.h>
#include <sys/time.h>
#include <errno.h>
#endif
#include "http_recv_control.h"
#include <stdbool.h>
#ifdef PLAYER_SSL
#include <ze_transport_ssl.h>
#endif
#include <player_log.h>
#include <lisa_mem.h>
#include "dns.h"
#ifdef LISA_PLAYER_DECODE_LOG_AUDIO_CACHE
#include "lisa_log.h"
#endif

#define TAG "player_http"

#define HTTPS_PORT (443)
#define HTTP_PORT (80)
#define HTTPS_RECV_TIMEOUT (3000)
#define HTTP_CONNECT_TIMEOUT_MS (3000)
#define HEADER_MAX_LEN (4 * 1024)
#define HEADER_TRANSFER_ENCODING "Transfer-Encoding"
#define HEADER_TRANSFER_LOCATION "Location"
#define HEADER_TRANSFER_RANGE "Accept-Ranges"
#define HEADER_TRANSFER_ENCODING_LEN (sizeof(HEADER_TRANSFER_ENCODING) - 1U)
#define HEADER_TRANSFER_LOCATION_LEN (sizeof(HEADER_TRANSFER_LOCATION) - 1U)
#define HEADER_TRANSFER_RANGE_LEN (sizeof(HEADER_TRANSFER_RANGE) - 1U)

// 标签 包含<!DOCTYPE html、<?xml等包含400、502等错误码
#define HTML_TAG '<' //网页标签
// json开头
#define JSON_TAG '{' //网页标签

#define NET_MALLOC lisa_mem_alloc
#define NET_CALLOC lisa_mem_calloc
#define NET_FREE lisa_mem_free

extern bool netdev_is_wifi(void);

struct NetworkContext {
	int mocked;
#ifdef PLAYER_SSL
	ze_transport_ssl_t ssl;
#endif
	int end_retry;
	uint32_t read_retry_count;
#ifdef LISA_PLAYER_DECODE_LOG_AUDIO_CACHE
	uint64_t last_recv_exit_ms;
#endif
};

__attribute__((weak)) void lisaplayer_http_connected_hook()
{
	LISA_PLY_LOGV(TAG, "lisaplayer http connected hook");
}

__attribute__((weak)) void lisaplayer_http_received_hook(int size)
{
	LISA_PLY_LOGV(TAG, "lisaplayer http received %d hook", size);
}

__attribute__((weak)) void lisaplayer_http_recv1frame_hook(int body_len)
{
	LISA_PLY_LOGV(TAG, "lisaplayer http receive first frame %d hook", body_len);
}

static uint32_t _http_get_read_retry_count(uint32_t read_retry_count)
{
	return read_retry_count > 0 ? read_retry_count : READ_RETRY_CNT;
}

static HTTPStatus_t _get_url_address(const char *pUrl, size_t urlLen, const char **pAddress,
		size_t *pAddressLen, uint16_t *const pPort, const char **pPath, size_t *pPathLen)
{
	/* http-parser status. Initialized to 1 to signify failure. */
	int parserStatus = 1;
	struct http_parser_url urlParser;
	HTTPStatus_t httpStatus = HTTPSuccess;

	/* Sets all members in urlParser to 0. */
	http_parser_url_init(&urlParser);

	if ((pUrl == NULL) || (pAddress == NULL) || (pAddressLen == NULL)) {
		LogError(("NULL parameter passed to get_url_address()."));
		httpStatus = HTTPInvalidParameter;
	}

	if (httpStatus == HTTPSuccess) {
		parserStatus = http_parser_parse_url(pUrl, urlLen, 0, &urlParser);

		if (parserStatus != 0) {
			LogError(("Error parsing the input URL %.*s. Error code: %d.", (int32_t)urlLen, pUrl,
					parserStatus));
			httpStatus = HTTPParserInternalError;
		}
	}

	if (httpStatus == HTTPSuccess) {
		*pAddressLen = (size_t)(urlParser.field_data[UF_HOST].len);
		uint16_t querylen = (uint16_t)(urlParser.field_data[UF_QUERY].len);
		*pPathLen = (size_t)(urlParser.field_data[UF_PATH].len);
		*pPort = urlParser.port;
		if (urlParser.field_data[UF_QUERY].len > 0) {
			*pPathLen += (querylen + 1);
		}
		if (*pAddressLen == 0) {
			httpStatus = HTTPNoResponse;
			*pAddress = NULL;
		} else {
			*pAddress = &pUrl[urlParser.field_data[UF_HOST].off];
			*pPath = &pUrl[urlParser.field_data[UF_PATH].off];
		}
	}

	if (httpStatus != HTTPSuccess) {
		LogError(("Error parsing the address from URL %s. Error code %d", pUrl, httpStatus));
	}

	return httpStatus;
}

#if defined(R328_PLATFORM) || defined(R528_PLATFORM) || defined(RK3506_PLATFORM) || defined(LINUX_PLATFORM)
static int skt_set_nonblocking(int socket, int on_off)
{
	int flags_orig, flags_new;

	// Get current socket flags; return if error.
	flags_orig = fcntl(socket, F_GETFL, 0);
	if (flags_orig < 0) return -1;

	// Adjust flags.
	if (on_off != 0)
		flags_new = flags_orig | O_NONBLOCK;
	else
		flags_new = flags_orig & ~O_NONBLOCK;

	// Set socket to blocking/nonblocking; return if error.
	if (fcntl(socket, F_SETFL, flags_new) < 0) {
		// Set flags back to where they were.
		fcntl(socket, F_SETFL, flags_orig);
		// And return.
		return -1;
	}
	return 0;
}
#endif

static void _ms_to_timeval(int timeout_ms, struct timeval *tv)
{
	if (timeout_ms == -1) {
		tv = NULL;
	}

	tv->tv_sec = timeout_ms / 1000;
	tv->tv_usec = (timeout_ms - (tv->tv_sec * 1000)) * 1000;
}

#ifdef PLAYER_SSL
int32_t _ssl_recv(NetworkContext_t *pNetworkContext, void *pBuffer, size_t bytesToRecv)
{
	int read_len = 0;
	int retry_cnt = 0;
	const uint32_t read_retry_count = _http_get_read_retry_count(pNetworkContext->read_retry_count);
#ifdef LISA_PLAYER_DECODE_LOG_AUDIO_CACHE
	uint64_t recv_start_ms = lisa_os_get_ticks();
	uint32_t outside_cost_ms = pNetworkContext->last_recv_exit_ms ?
			(uint32_t)(recv_start_ms - pNetworkContext->last_recv_exit_ms) : 0;
	#endif

	do {
		#if CONFIG_SAL_USING_POSIX
			if (!netdev_is_wifi()) {
		#else
			if (0) {
		#endif
			/* Use 4G module TCP recv for SSL transport */
			read_len = recv(pNetworkContext->mocked, pBuffer, bytesToRecv, 0);
			if (read_len < 0 && errno == EAGAIN) {
				LISA_PLY_LOGE(TAG, "[%d]ssl recv timeout and retry", __LINE__);
				lisa_thread_mdelay(10);
				retry_cnt++;
			} else {
				break;
			}
		} else {
			read_len = ze_transport_ssl_recv(&(pNetworkContext->ssl), pNetworkContext->mocked, pBuffer, bytesToRecv, 0);
			if (read_len == MBEDTLS_ERR_SSL_TIMEOUT) {
				LISA_PLY_LOGE(TAG, "[%d]ssl recv timeout and retry", __LINE__);
				lisa_thread_mdelay(10);
				retry_cnt++;
			} else {
				break;
			}
		}
	} while (((uint32_t)retry_cnt < read_retry_count) &&
		!http_recv_is_cancelled(&pNetworkContext->end_retry));

	lisaplayer_http_received_hook(read_len);
#ifdef LISA_PLAYER_DECODE_LOG_AUDIO_CACHE
	uint64_t recv_end_ms = lisa_os_get_ticks();
	pNetworkContext->last_recv_exit_ms = recv_end_ms;
	LISA_LOGI(TAG, "read_len:%d,cost:%u ms,outside:%u ms", read_len,
			(unsigned int)(recv_end_ms - recv_start_ms), outside_cost_ms);
#endif
	return read_len;
}

int32_t _ssl_send(NetworkContext_t *pNetworkContext, const void *pBuffer, size_t bytesToSend)
{
	#if CONFIG_SAL_USING_POSIX
		if (!netdev_is_wifi()) {
	#else
		if (0) {
	#endif
		/* Use 4G module TCP send for SSL transport */
		return send(pNetworkContext->mocked, pBuffer, bytesToSend, 0);
	} else {
		return ze_transport_ssl_send(
				&(pNetworkContext->ssl), pNetworkContext->mocked, (char *)pBuffer, bytesToSend, 0);
	}
}
#endif

int32_t _recv(NetworkContext_t *pNetworkContext, void *pBuffer, size_t bytesToRecv)
{
	int read_len = 0;
	const uint32_t read_retry_count = _http_get_read_retry_count(pNetworkContext->read_retry_count);
	const uint32_t poll_limit = http_recv_poll_limit(read_retry_count);
	uint32_t poll_count = 0;
#ifdef LISA_PLAYER_DECODE_LOG_AUDIO_CACHE
	uint64_t recv_start_ms = lisa_os_get_ticks();
	uint32_t outside_cost_ms = pNetworkContext->last_recv_exit_ms ?
			(uint32_t)(recv_start_ms - pNetworkContext->last_recv_exit_ms) : 0;
#endif

	do {
		read_len = recv(pNetworkContext->mocked, pBuffer, bytesToRecv, 0);
		if (read_len < 0 && (errno == EWOULDBLOCK || errno == EINTR)) {
			poll_count++;
			if ((poll_count % HTTP_RECV_POLLS_PER_RETRY) == 0U) {
				LISA_PLY_LOGE(TAG, "[%d]recv timeout and retry", __LINE__);
			}
		} else {
			break;
		}
	} while (poll_count < poll_limit &&
		!http_recv_is_cancelled(&pNetworkContext->end_retry));

	lisaplayer_http_received_hook(read_len);
#ifdef LISA_PLAYER_DECODE_LOG_AUDIO_CACHE
	uint64_t recv_end_ms = lisa_os_get_ticks();
	pNetworkContext->last_recv_exit_ms = recv_end_ms;
	LISA_LOGI(TAG, "bytesToRecv:%d,read_len:%d,cost:%u ms,outside:%u ms",
			bytesToRecv, read_len,
			(unsigned int)(recv_end_ms - recv_start_ms), outside_cost_ms);
#endif

	return read_len;
}

int32_t _send(NetworkContext_t *pNetworkContext, const void *pBuffer, size_t bytesToSend)
{
	return send(pNetworkContext->mocked, pBuffer, bytesToSend, 0);
}

#ifdef PLAYER_SSL
static int _connect_socket(const char *host, uint16_t port, bool use_ssl, ze_transport_ssl_t *ssl)
#else
static int _connect_socket(const char *host, uint16_t port, bool use_ssl)
#endif
{
	DNS_RESOLVE_FROM dns_from = DNS_RESOLVE_F_NONE;
	struct sockaddr remote_ip = {0};
	memset(&remote_ip, 0, sizeof(struct sockaddr));

CONN_FAIL_DNS_CACHE_RETRY:
	// if stream_host is not ip address, resolve it AF_INET,servername,&serveraddr.sin_addr
	if (inet_pton(AF_INET, host, &((struct sockaddr_in *)&remote_ip)->sin_addr) != 1) {
		if (dns_resolve(host, &remote_ip, &dns_from) < 0) {
			LISA_PLY_LOGE(TAG, "dns parser fail");
			return -1;
		}
	}

	if (port != 0) {
		LISA_PLY_LOGD(TAG, "connect socket with %d port", port);
	}

	((struct sockaddr_in *)&remote_ip)->sin_family = AF_INET;
#ifdef PLAYER_SSL
	if (use_ssl) {
		((struct sockaddr_in *)&remote_ip)->sin_port = htons((port != 0)? port:HTTPS_PORT);
	} else {
#endif
		((struct sockaddr_in *)&remote_ip)->sin_port = htons((port != 0)? port:HTTP_PORT);
#ifdef PLAYER_SSL
	}
#endif

	int tcp_socket;

	tcp_socket = socket(AF_INET, SOCK_STREAM, 0);
	if (tcp_socket < 0) {
		LISA_PLY_LOGE(TAG, "socket create failed\n");
		goto ERR_SOCKET;
	}

	int ret;

	// connect socket
#ifdef PLAYER_SSL
	if (use_ssl) {
		#if CONFIG_SAL_USING_POSIX
			if (!netdev_is_wifi()) {
		#else
			if (0) {
		#endif
			/* 4G module: SSL handled by ML307 hardware, just connect */
			LISA_PLY_LOGD(TAG, "ssl %d connect (4G module SSL)...", tcp_socket);
			setsockopt(tcp_socket, SOL_SOCKET, SO_SSL_CONFIG, &use_ssl, sizeof(use_ssl));
			ret = connect(tcp_socket, (struct sockaddr *)(&remote_ip), sizeof(struct sockaddr));
			if (!ret) {
				LISA_PLY_LOGE(TAG, "4G SSL connect failed");
				delete_ip(host);
				if (dns_from == DNS_RESOLVE_F_CACHE) {
					dns_from = DNS_RESOLVE_F_NONE;
					memset(&remote_ip, 0, sizeof(struct sockaddr));
					closesocket(tcp_socket);
					LISA_PLY_LOGW(TAG, "use dns cache connect fail, delete cache and retry");
					goto CONN_FAIL_DNS_CACHE_RETRY;
				}
				goto ERR_BLOCK;
			}
			LISA_PLY_LOGD(TAG, "ssl %d connected (hardware SSL)", tcp_socket);
		} else {
			/* Standard platform: Use mbedtls for SSL */
			LISA_PLY_LOGD(TAG, "ssl %d connect...", tcp_socket);
			ret = ze_transport_ssl_connect(ssl, tcp_socket, &remote_ip, sizeof(struct sockaddr), "desktop");
			if (ret != 0) goto ERR_BLOCK;
			// set timeout for negotiate and recv
			ze_transport_ssl_set_recvtimeout(ssl, HTTPS_RECV_TIMEOUT);
			// negotiate
			LISA_PLY_LOGD(TAG, "ssl %d negotiate start", tcp_socket);
			ret = ze_transport_ssl_negotiate(ssl, tcp_socket, "desktop");
			if (ret != 0) {
				ze_transport_ssl_close(ssl, tcp_socket);
				delete_ip(host);
				if (dns_from == DNS_RESOLVE_F_CACHE) {
					// 重置参数
					dns_from = DNS_RESOLVE_F_NONE;
					memset(&remote_ip, 0, sizeof(struct sockaddr));
					// 释放socket
					closesocket(tcp_socket);
					LISA_PLY_LOGW(TAG, "use dns cache connect fail, delete cache and retry");
					goto CONN_FAIL_DNS_CACHE_RETRY;
				}
				LISA_PLY_LOGE(TAG, "connect %d socket failed", tcp_socket);
				goto ERR_BLOCK;
			}
			LISA_PLY_LOGD(TAG, "ssl %d negotiate end", tcp_socket);
		}
	} else {
#endif
		struct timeval tv = {0};
		_ms_to_timeval(HTTP_RECV_POLL_TIMEOUT_MS, &tv);

		/* Standard platform: Set non-blocking mode for connection timeout */
	#ifdef PLAYER_SUPPORT_SET_CONNECT_TIMEOUT
		// 先设置为非阻塞模式
		int non_blocked = 0;
	#if defined(R328_PLATFORM) || defined(R528_PLATFORM) || defined(RK3506_PLATFORM) || defined(LINUX_PLATFORM)
		ret = skt_set_nonblocking(tcp_socket, non_blocked);
	#else
		ret = ioctlsocket(tcp_socket, FIONBIO, &non_blocked);
	#endif
		if (ret < 0) {
			LISA_PLY_LOGE(TAG, "set %d socket non block mode fail %d", tcp_socket, ret);
			goto ERR_BLOCK;
		}
	#endif
		setsockopt(tcp_socket, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		_ms_to_timeval(HTTP_RECV_RETRY_WINDOW_MS, &tv);
		setsockopt(tcp_socket, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		ret = connect(tcp_socket, (struct sockaddr *)(&remote_ip), sizeof(struct sockaddr));
		if (ret < 0) {
			LISA_PLY_LOGE(TAG, "connect %d socket timeout %d", tcp_socket, ret);
			delete_ip(host);
			goto ERR_BLOCK;
		}
	#ifdef PLAYER_SUPPORT_SET_CONNECT_TIMEOUT
		non_blocked = 0;
	#if defined(R328_PLATFORM) || defined(R528_PLATFORM) || defined(RK3506_PLATFORM) || defined(LINUX_PLATFORM)
		ret = skt_set_nonblocking(tcp_socket, non_blocked);
	#else
		ret = ioctlsocket(tcp_socket, FIONBIO, &non_blocked);
	#endif
		if (ret < 0) {
			LISA_PLY_LOGE(TAG, "set %d socket block mode fail %d", tcp_socket, ret);
			goto ERR_BLOCK;
		}
	#else
		if (ret != 0) {
			LISA_PLY_LOGE(TAG, "connect %d socket fail %d", tcp_socket, ret);
			goto ERR_BLOCK;
		}
	#endif
#ifdef PLAYER_SSL
	}
#endif

	lisaplayer_http_connected_hook();

	return tcp_socket;
ERR_BLOCK:

	closesocket(tcp_socket);
ERR_SOCKET:
	return -1;
}

#ifdef PLAYER_SSL
static void _close_socket(int tcp_socket, ze_transport_ssl_t *ssl, bool use_ssl)
{
	LISA_PLY_LOGD(TAG, "close in");
	if (tcp_socket < 0) return;
	/* Standard platform: Close SSL context first, then socket */
	if (use_ssl) {
		ze_transport_ssl_close(ssl, tcp_socket);
	}
	// shutdown(tcp_socket, 0x01);
	closesocket(tcp_socket);

	LISA_PLY_LOGD(TAG, "close out");
}
#else
static void _close_socket(int tcp_socket, bool use_ssl)
{
	LISA_PLY_LOGD(TAG, "close in");
	if (tcp_socket < 0) return;
	// shutdown(tcp_socket, 0x01);

	closesocket(tcp_socket);
	LISA_PLY_LOGD(TAG, "close out");
}
#endif

static bool _check_html(char *resp)
{
	if (resp[0] == HTML_TAG || resp[0] == JSON_TAG) {
		return true;
	}
	return false;
}

static bool _check_audio(char *resp)
{
	return false;
}

static int _add_header(HTTPRequestHeaders_t *req_header, char *headers, uint32_t length)
{
	if (!headers || length <= 0) return 0;
	int ret = 0;
	char *http_headers = headers;
	char *header_name = NULL;
	char *header_value = NULL;
	char *headers_end = http_headers + length;
	char *ptr = NULL;
	uint32_t header_name_len = 0;
	uint32_t header_val_len = 0;

	do {
		header_name = http_headers;
		if ((ptr = strstr(http_headers, ":")) != NULL) {
			header_name_len = ptr - header_name;
		} else {
			LISA_PLY_LOGE(TAG, "check header error");
			ret = -1;
			break;
		}
		http_headers = ptr + 1;
		header_value = http_headers;
		if ((ptr = strstr(http_headers, "&")) != NULL) {
			header_val_len = ptr - header_value;
		} else {
			header_val_len = headers_end - header_value;
		}
		if (ptr != NULL)
			http_headers = ptr + 1;
		else
			http_headers = NULL;

		HTTPStatus_t status = HTTPClient_AddHeader(
				req_header, header_name, header_name_len, header_value, header_val_len);
		if (status != HTTPSuccess) {
			LISA_PLY_LOGE(TAG, "add header error name %.*s value %.*s", header_name_len,
					header_name, header_val_len, header_value);
			return -1;
		}
		if (http_headers == NULL) break;

	} while (1);

	return ret;
}

static int _http_client_connect(NetContext *c, const char *url, const char *header, int header_len)
{
	if (!c || !url) return -1;
	HTTPStatus_t http_status = HTTPSuccess;
	const char *address = NULL;
	const char *out_path = NULL;
	uint16_t port = 0;
	size_t host_len;
	size_t path_len;
	http_status = _get_url_address(url, strlen(url), &address, &host_len, &port, &out_path, &path_len);
	if (http_status != HTTPSuccess) {
		LISA_PLY_LOGE(TAG, "get url address failed\n");
		return AVERROR_OPEN_FAIL;
	}
	c->port = port;

	// get host
	char *host = NET_MALLOC(host_len + 1);
	if (!host) {
		LISA_PLY_LOGE(TAG, "http connect failed because malloc host failed\n");
		return AVERROR_OPEN_FAIL;
	}
	memcpy(host, address, host_len);
	host[host_len] = '\0';

	// get path
	char *path = NET_MALLOC(path_len + 1);
	if (!path) {
		LISA_PLY_LOGE(TAG, "http connect failed because malloc path failed\n");
		NET_FREE(host);
		return AVERROR_OPEN_FAIL;
	}
	memcpy(path, out_path, path_len);
	path[path_len] = '\0';

	LISA_PLY_LOGD(TAG, "host: %s, port: %d, path: %s", host, port, path);

	// get ip
	bool use_ssl = false;

	c->use_ssl = use_ssl;
	NetworkContext_t *net_context = NET_CALLOC(1, sizeof(NetworkContext_t));
	if (!net_context) {
		LISA_PLY_LOGE(TAG, "malloc net_context failed\n");
		goto ERR_SOCKET;
	}
#ifdef PLAYER_SSL
	int tcp_socket = _connect_socket((const char *)host, port, use_ssl, &(net_context->ssl));
#else
	int tcp_socket = _connect_socket((const char *)host, port, use_ssl);
#endif
	if (tcp_socket < 0) {
		// 原始链接是HTTP, 则直接用HTTP重试
		if (strncmp(url, "http:", 5) == 0) {
			use_ssl = false;
			c->use_ssl = use_ssl;
			LISA_PLY_LOGI(TAG, "connect socket retry by http");
			tcp_socket = _connect_socket((const char *)host, port, use_ssl, &(net_context->ssl));
			if (tcp_socket < 0) {
				LISA_PLY_LOGE(TAG, "connect socket fail by http");
				goto ERR_SOCKET;
			}
		} else {
#ifdef PLAYER_SSL
			use_ssl = true;
			c->use_ssl = use_ssl;
			LISA_PLY_LOGI(TAG, "connect socket retry by ssl");
			tcp_socket = _connect_socket((const char *)host, port, use_ssl, &(net_context->ssl));
			if (tcp_socket < 0) {
				LISA_PLY_LOGE(TAG, "connect socket fail by ssl");
				goto ERR_SOCKET;
			}
#endif
		}
	}
	net_context->mocked = tcp_socket;
	http_recv_clear_cancel(&net_context->end_retry);
	net_context->read_retry_count = _http_get_read_retry_count(c->read_retry_count);

	// add headers and reqestinfo
	HTTPRequestHeaders_t req_header = {0};
	req_header.pBuffer = (uint8_t *)c->header_buffer;
	req_header.bufferLen = HEADER_MAX_LEN;
	HTTPRequestInfo_t *req_info = NET_CALLOC(1, sizeof(HTTPRequestInfo_t));
	if (!req_info) {
		LISA_PLY_LOGE(TAG, "malloc req info failed\n");
		goto ERR_MALLOC_REQ;
	}

	req_info->pMethod = HTTP_METHOD_GET;
	req_info->methodLen = sizeof(HTTP_METHOD_GET) - 1U;
	req_info->pPath = path;
	req_info->pathLen = path_len;
	req_info->pHost = host;
	req_info->hostLen = host_len;
	req_info->reqFlags |= HTTP_REQUEST_KEEP_ALIVE_FLAG;
	c->req_info = req_info;

	http_status = HTTPClient_InitializeRequestHeaders(&req_header, req_info);
	if (http_status != HTTPSuccess) {
		LISA_PLY_LOGE(TAG, "init header failed error \n");
		goto ERR_MALLOC_TRANS;
	}

	if (_add_header(&req_header, (char *)header, header_len) != 0) {
		LISA_PLY_LOGE(TAG, "add header error");
		goto ERR_MALLOC_TRANS;
	}

	// send header request get content len
	TransportInterface_t *trans_info = NET_CALLOC(1, sizeof(TransportInterface_t));
	if (!trans_info) {
		LISA_PLY_LOGE(TAG, "malloc transport interface failed\n");
		goto ERR_MALLOC_TRANS;
	}

	trans_info->pNetworkContext = net_context;
#ifdef PLAYER_SSL
	if (use_ssl) {
		trans_info->recv = _ssl_recv;
		trans_info->send = _ssl_send;
	} else {
#endif
		trans_info->recv = _recv;
		trans_info->send = _send;
#ifdef PLAYER_SSL
	}
#endif
	c->trans_info = trans_info;
	HTTPResponse_t *response = NET_CALLOC(1, sizeof(HTTPResponse_t));
	if (!response) {
		LISA_PLY_LOGE(TAG, "malloc response failed\n");
		goto ERR_MALLOC_RESP;
	}

	response->pBuffer = (uint8_t *)NET_CALLOC(1, HEADER_MAX_LEN);
	if (!response->pBuffer) {
		LISA_PLY_LOGE(TAG, "malloc response buf failed\n");
		goto ERR_MALLOC_RESP_BUF;
	}

	response->bufferLen = HEADER_MAX_LEN;

	// http header request
	LISA_PLY_LOGD(TAG, "http send...");
	http_status = HTTPClient_Send(trans_info, &req_header, NULL, 0, response, 0);
	if (http_status != HTTPSuccess) {
		LISA_PLY_LOGE(TAG, "http send failed\n");
		goto ERR_ADD_HEADER;
	}

CHECK_RESP:
	if (response->statusCode == 301 || response->statusCode == 302) {
		LISA_PLY_LOGI(TAG, "redirect url %d", response->statusCode);
		char *location = NULL;
		int len = 0;
		http_status = HTTPClient_ReadHeader(response, HEADER_TRANSFER_LOCATION,
				HEADER_TRANSFER_LOCATION_LEN, (const char **)&location, (size_t *)&len);
		if (http_status == HTTPSuccess) {
			_close_socket(tcp_socket, &(net_context->ssl), use_ssl);
			tcp_socket = -1;

			http_status = _get_url_address(location, len, &address, &host_len, &port, &out_path, &path_len);
			if (http_status != HTTPSuccess) {
				LISA_PLY_LOGE(TAG, "get url address failed\n");
				goto ERR_ADD_HEADER;
			}
			c->port = port;

			// get host
			lisa_mem_free(host);
			host = NULL;
			host = NET_MALLOC(host_len + 1);
			if (!host) {
				LISA_PLY_LOGE(TAG, "http connect failed because malloc host failed\n");
				goto ERR_ADD_HEADER;
			}
			memcpy(host, address, host_len);
			host[host_len] = '\0';

			// get path
			if (path) {
				lisa_mem_free(path);
				path = NULL;
			}
			path = NET_MALLOC(path_len + 1);
			if (!path) {
				LISA_PLY_LOGE(TAG, "http connect failed because malloc path failed\n");
				goto ERR_ADD_HEADER;
			}
			memcpy(path, out_path, path_len);
			path[path_len] = '\0';

			req_info->pPath = path;
			req_info->pathLen = path_len;
			req_info->pHost = host;
			req_info->hostLen = host_len;

			LISA_PLY_LOGI(TAG, "new location, host: %s, path: %s", host, path);

			// check use ssl
			if (strncmp(location, "https", 5) == 0) {
				use_ssl = true;
			} else {
				use_ssl = false;
			}
			c->use_ssl = use_ssl;
			// connect retry
			goto CONNECT_RETRY;
		} else if (http_status == HTTPInvalidResponse) {
			LISA_PLY_LOGE(TAG, "status code 301 get Location failed: %d", http_status);
			goto ERR_ADD_HEADER;
		}
	}
	// parser http response
	LISA_PLY_LOGD(TAG, "content len: %d, body len: %d", response->contentLength, response->bodyLen);

	lisaplayer_http_recv1frame_hook(response->bodyLen);

	if (response->contentLength <= 0) {
		c->seekable = false;
		c->filesize = -1;
		char *transfer = NULL;
		int len = 0;
		http_status = HTTPClient_ReadHeader(response, HEADER_TRANSFER_ENCODING,
				HEADER_TRANSFER_ENCODING_LEN, (const char **)&transfer, (size_t *)&len);
		if (http_status == HTTPSuccess) {
			response->chunked = 1;
		} else if (http_status == HTTPInvalidResponse) {
			LISA_PLY_LOGE(TAG, "read %s header error: %d", HEADER_TRANSFER_ENCODING, http_status);
			goto ERR_ADD_HEADER;
		}
	} else {
		c->filesize = response->contentLength;
		char *header_range = NULL;
		int len = 0;
		http_status = HTTPClient_ReadHeader(response, HEADER_TRANSFER_RANGE,
				HEADER_TRANSFER_RANGE_LEN, (const char **)&header_range, (size_t *)&len);
		c->seekable = true;
	}

#ifdef PLAYER_SSL
	if (response->pBody == NULL)
	{
		LISA_PLY_LOGE(TAG, "response body invalid, content len: %d, eof: %d !!!",
							response->contentLength,
							response->eof);
		goto ERR_ADD_HEADER;
	}

	// LISA_PLY_LOGD(TAG, "response body: %s", response->pBody);

	if (_check_html((char *)response->pBody) && !_check_audio((char *)response->pBody)) {
		if (use_ssl == true) {
			LISA_PLY_LOGE(TAG, "not audio");
			goto ERR_ADD_HEADER;
		}
		// 强制使用https
		use_ssl = true;
		// 原始连接如果是https重试，如果是http不处理
		LISA_PLY_LOGI(TAG, "check audio retry");
		c->use_ssl = true;
		_close_socket(tcp_socket, &(net_context->ssl), use_ssl);
		tcp_socket = -1;

CONNECT_RETRY:
		tcp_socket = _connect_socket((const char *)host, port, use_ssl, &(net_context->ssl));
		if (tcp_socket < 0) {
			LISA_PLY_LOGE(TAG, "connect socket failed\n");
			goto ERR_ADD_HEADER;
		}

		LISA_PLY_LOGD(TAG, "connect retry socket %d", tcp_socket);
		trans_info->pNetworkContext->mocked = tcp_socket;

		http_status = HTTPClient_InitializeRequestHeaders(&req_header, req_info);
		if (http_status != HTTPSuccess) {
			LISA_PLY_LOGE(TAG, "init header failed error \n");
			goto ERR_ADD_HEADER;
		}
		if (_add_header(&req_header, (char *)header, header_len) != 0) {
			LISA_PLY_LOGE(TAG, "add header error");
			goto ERR_ADD_HEADER;
		}

		if (use_ssl) {
			LISA_PLY_LOGD(TAG, "https send...");
			trans_info->recv = _ssl_recv;
			trans_info->send = _ssl_send;
		} else {
			LISA_PLY_LOGD(TAG, "http send...");
			trans_info->recv = _recv;
			trans_info->send = _send;
		}

		response->eof = 0;
		http_status = HTTPClient_Send(trans_info, &req_header, NULL, 0, response, 0);
		if (http_status != HTTPSuccess) {
			LISA_PLY_LOGE(TAG, "http send failed\n");
			goto ERR_ADD_HEADER;
		}
		goto CHECK_RESP;
	}
#endif
	c->response = response;

	return 0;

ERR_ADD_HEADER:
	NET_FREE(response->pBuffer);
ERR_MALLOC_RESP_BUF:
	NET_FREE(response);
	c->response = NULL;
ERR_MALLOC_RESP:
	NET_FREE(trans_info);
	c->trans_info = NULL;
ERR_MALLOC_TRANS:
	NET_FREE(req_info);
	c->req_info = NULL;
ERR_MALLOC_REQ:
#ifdef PLAYER_SSL
	_close_socket(tcp_socket, &(net_context->ssl), use_ssl);
#else
	_close_socket(tcp_socket, use_ssl);
#endif
ERR_SOCKET:
	if (net_context) {
		NET_FREE(net_context);
	}
	NET_FREE(path);
	NET_FREE(host);
	return -1;
}

static int _http_client_close(NetContext *c)
{
	if (c->trans_info && c->trans_info->pNetworkContext) {
		if (c->trans_info->pNetworkContext->mocked >= 0) {
#ifdef PLAYER_SSL
			_close_socket(c->trans_info->pNetworkContext->mocked,
					&(c->trans_info->pNetworkContext->ssl), c->use_ssl);
#else
			_close_socket(c->trans_info->pNetworkContext->mocked, c->use_ssl);
#endif
			c->trans_info->pNetworkContext->mocked = -1;
		}
	}
	return 0;
}

static int _http_client_destory(NetContext *c)
{
	if (c->response) {
		if (c->response->pBuffer) {
			NET_FREE(c->response->pBuffer);
			c->response->pBuffer = NULL;
		}
		NET_FREE(c->response);
		c->response = NULL;
	}
	if (c->trans_info) {
		if (c->trans_info->pNetworkContext) {
			NET_FREE(c->trans_info->pNetworkContext);
			c->trans_info->pNetworkContext = NULL;
		}
		NET_FREE(c->trans_info);
		c->trans_info = NULL;
	}
	if (c->req_info) {
		if (c->req_info->pPath) {
			NET_FREE((void *)(c->req_info->pPath));
			c->req_info->pPath = NULL;
		}
		if (c->req_info->pHost) {
			NET_FREE((void *)(c->req_info->pHost));
			c->req_info->pHost = NULL;
		}
		NET_FREE(c->req_info);
		c->req_info = NULL;
	}
	c->filesize = 0;
	c->pos = 0;
	c->use_ssl = false;
	return 0;
}

static int _http_client_read(NetContext *c, int size)
{
	if (!c->trans_info) return -1;
	if (c->response->eof) return 0;
	c->response->bufferLen = size;
	HTTPStatus_t http_status = HTTPClient_Recv(c->trans_info, c->response);
	if (http_status != HTTPSuccess) {
		return -1;
	}
	return c->response->bufferLen;
}

static int _http_open_retry(NetContext *c, int64_t pos) {
	_http_client_close(c);
	http_recv_clear_cancel(&c->trans_info->pNetworkContext->end_retry);
	c->response->eof = 0;
	c->resp_read_len = 0;
	// connect socket
	int tcp_socket =
#ifdef PLAYER_SSL
			_connect_socket(c->req_info->pHost, c->port, c->use_ssl, &(c->trans_info->pNetworkContext->ssl));
#else
			_connect_socket(c->req_info->pHost, c->port, c->use_ssl);
#endif
	if (tcp_socket < 0) return -1;
	c->trans_info->pNetworkContext->mocked = tcp_socket;
	c->trans_info->pNetworkContext->read_retry_count = _http_get_read_retry_count(c->read_retry_count);

	// add header
	HTTPRequestHeaders_t req_header = {0};
	req_header.pBuffer = (uint8_t *)c->header_buffer;
	req_header.bufferLen = HEADER_MAX_LEN;
	HTTPStatus_t http_status = HTTPSuccess;
	http_status = HTTPClient_InitializeRequestHeaders(&req_header, c->req_info);
	if (http_status != HTTPSuccess) return -1;
	http_status = HTTPClient_AddRangeHeader(&req_header, pos, c->filesize - 1);

	if (_add_header(&req_header, c->headers, c->header_len) != 0) {
		LISA_PLY_LOGE(TAG, "add header error");
		return -1;
	}

	c->response->bufferLen = HEADER_MAX_LEN;
	// send request
	http_status = HTTPClient_Send(c->trans_info, &req_header, NULL, 0, c->response, 0);
	if (http_status != HTTPSuccess) return -1;
	c->pos = pos;
	return 0;
}

static int _http_client_seek(NetContext *c, int64_t pos, int whence)
{
	if (!c || !c->response) return -1;
	if (c->response->bodyLen > 0) {
		const int64_t end_pos = c->pos - 1 + c->response->bodyLen;
		const int64_t start_pos = c->pos - c->resp_read_len;
		if (pos <= end_pos && pos >= start_pos) {
			c->resp_read_len = pos - start_pos;
			c->response->bodyLen = end_pos + 1 - pos;
			c->pos = pos;
			return pos;
		}
	} else {
		int64_t read_pos = c->pos;
		int64_t start_pos = read_pos - c->response->bufferLen;
		start_pos = start_pos < 0 ? 0 : start_pos;
		const int64_t end_pos = c->pos - 1;
		if (pos <= end_pos && pos >= start_pos) {
			if (pos - start_pos >= 0) {
				if (c->response->headersLen <= 0) {
					memmove(c->response->pBuffer, c->response->pBuffer + pos - start_pos,
							end_pos + 1 - pos);
					c->response->pBody = c->response->pBuffer;
				} else {
					c->response->pBody = c->response->pBody + pos;
				}
				c->response->bodyLen = end_pos + 1 - pos;
				c->resp_read_len = 0;
			}
			c->pos = pos;
			return pos;
		}
	}
	if (c->filesize <= 0 || !c->seekable) return -1;
	if (_http_open_retry(c, pos) < 0) return -1;

	return pos;
}

static int http_open(URLContext *h, const char *url, int flags)
{
	NetContext *c = h->priv_data;
	if (h->http_read_retry_count > 0) {
		c->read_retry_count = h->http_read_retry_count;
	} else if (c->read_retry_count == 0) {
		c->read_retry_count = READ_RETRY_CNT;
	}
	if (!c->header_buffer) {
		c->header_buffer = NET_MALLOC(HEADER_MAX_LEN);
		if (!c->header_buffer) {
			return AVERROR_OPEN_FAIL;
		}
	} else {
		return AVERROR_OPEN_FAIL;
	}
	if (h->param && h->param_len > 0) {
		c->headers = NET_MALLOC(h->param_len + 1);
		memcpy(c->headers, h->param, h->param_len);
		c->headers[h->param_len] = '\0';
		c->header_len = h->param_len;
	}
	int ret = _http_client_connect(c, url, c->headers, c->header_len);
	if (ret != 0) return AVERROR_OPEN_FAIL;
	c->pos = 0;
	c->resp_read_len = 0;
	return AVERROR_OK;
}

static int http_open_retry(URLContext *h, int64_t pos)
{
	NetContext *c = h->priv_data;
	if (!c) return -1;
	return _http_open_retry(c, pos);
}

static int http_read(URLContext *h, unsigned char *buf, int size)
{
	NetContext *c = h->priv_data;
	if (!c->response) return -1;
	if (c->response->eof) {
		if (c->response->bodyLen > 0) {
			LISA_PLY_LOGI(TAG, "http reach end %d %d by eof", size, c->response->bodyLen);
			int read_len = 0;
			if (size < c->response->bodyLen) {
				memcpy(buf, (c->response->pBody + c->resp_read_len), size);
				c->response->bodyLen -= size;
				c->resp_read_len += size;
				read_len += size;
				c->pos += read_len;
				return read_len;
			} else {
				memcpy(buf, (c->response->pBody + c->resp_read_len), c->response->bodyLen);
				c->resp_read_len += c->response->bodyLen;
				read_len += c->response->bodyLen;
				c->response->bodyLen = 0;
				c->pos += read_len;
				return read_len;
			}
		}
		return 0;
	}
	if (c->filesize > 0) {
		size = MIN(size, c->filesize - c->pos);
		if (size <= 0) return 0;
	}
	int read_len = 0;
	if (size <= c->response->bodyLen) {
		memcpy(buf, (c->response->pBody + c->resp_read_len), size);
		c->response->bodyLen -= size;
		c->resp_read_len += size;
		read_len += size;
	} else if (c->response->bodyLen > 0) {
		c->response->headersLen = 0;
		memcpy(buf, c->response->pBody + c->resp_read_len, c->response->bodyLen);
		read_len += c->response->bodyLen;
		c->resp_read_len = 0;
		const int left_body_len = c->response->bodyLen;
		const int read_total_len = size - left_body_len;
		c->response->bodyLen = 0;
		int current_size = 0;
		int left_size = read_total_len;
		while (current_size < read_total_len) {
			int read_buffer_size = MIN(left_size, HEADER_MAX_LEN);
			int result = _http_client_read(c, read_buffer_size);
			if (result > 0) {
				const int min_len = MIN(result, read_buffer_size);
				memcpy(buf + left_body_len + current_size, c->response->pBuffer, min_len);
				current_size += min_len;
				left_size -= min_len;
				read_len += min_len;
			} else {
				LISA_PLY_LOGD(TAG, "[%d] http read end %d, eof: %d",
					                __LINE__, result, c->response->eof);
				return result;
			}
			if (result < read_buffer_size) {
				LISA_PLY_LOGD(TAG, "[%d] result: %d, read_buffer_size: %d, eof: %d",
					                __LINE__, result, read_buffer_size, c->response->eof);
				break;
			} else if (result > read_buffer_size) {
				LISA_PLY_LOGD(TAG, "[%d] result: %d, read_buffer_size: %d, eof: %d",
					                __LINE__, result, read_buffer_size, c->response->eof);
				c->response->pBody = c->response->pBuffer;
				c->response->bodyLen = result - read_buffer_size;
				c->resp_read_len = current_size;
				break;
			}
		}
		if (read_len > HEADER_MAX_LEN) {
			memcpy(c->response->pBuffer, buf + (read_len - HEADER_MAX_LEN), HEADER_MAX_LEN);
			c->response->bufferLen = HEADER_MAX_LEN;
		}

	} else {
		c->response->headersLen = 0;
		int current_size = 0;
		int left_size = size;
		while (current_size < size) {
			int read_buffer_size = MIN(left_size, HEADER_MAX_LEN);
			int result = _http_client_read(c, read_buffer_size);
			const int min_len = MIN(result, read_buffer_size);
			if (result > 0) {
				memcpy(buf + current_size, c->response->pBuffer, min_len);
				current_size += min_len;
				left_size -= min_len;
				read_len += min_len;
			} else {
				LISA_PLY_LOGD(TAG, "[%d] http read end %d, eof: %d",
					                __LINE__, result, c->response->eof);
				return result;
			}
			if (result < read_buffer_size) {
				LISA_PLY_LOGD(TAG, "[%d] result: %d, read_buffer_size: %d, eof: %d",
					                __LINE__, result, read_buffer_size, c->response->eof);
				break;
			} else if (result > read_buffer_size) {
				LISA_PLY_LOGD(TAG, "[%d] result: %d, read_buffer_size: %d, eof: %d",
					               __LINE__, result, read_buffer_size, c->response->eof);
				c->response->bodyLen = result - read_buffer_size;
				c->resp_read_len = current_size;
				c->response->pBody = c->response->pBuffer;
				break;
			}
		}
		if (read_len > HEADER_MAX_LEN) {
			memcpy(c->response->pBuffer, buf + (read_len - HEADER_MAX_LEN), HEADER_MAX_LEN);
			c->response->bufferLen = HEADER_MAX_LEN;
		}
	}
	c->pos += read_len;
	return read_len;
}

static int64_t http_seek(URLContext *h, int64_t pos, int whence)
{
	NetContext *c = h->priv_data;
	if (!c) return -1;
	return _http_client_seek(c, pos, whence);
}

static int network_get_handle(URLContext *h)
{
	NetContext *c = h->priv_data;
	if (!c) return -1;
	return c->socket;
}

static long network_get_size(URLContext *h)
{
	NetContext *c = h->priv_data;
	if (!c) return -1;
	return c->filesize;
}

static long network_get_pos(URLContext *h)
{
	NetContext *c = h->priv_data;
	if (!c) return -1;
	return c->pos;
}

static int network_seekable(URLContext *h)
{
	NetContext *c = h->priv_data;
	if (!c) return -1;
	return c->seekable;
}

static int http_close(URLContext *h)
{
	NetContext *c = h->priv_data;
	if (!c) return -1;
	_http_client_close(c);
	_http_client_destory(c);
	if (c->header_buffer) {
		NET_FREE(c->header_buffer);
		c->header_buffer = NULL;
	}
	if (c->headers) {
		NET_FREE(c->headers);
		c->headers = NULL;
	}
	c->header_len = 0;
	return 0;
}

static int http_pre_close(URLContext *h)
{
	NetContext *c = h->priv_data;
	if (!c) return -1;

	if (c->trans_info && c->trans_info->pNetworkContext) {
		NetworkContext_t *network = c->trans_info->pNetworkContext;
		http_recv_request_cancel(&network->end_retry);
	}
	return 0;
}

const URLProtocol ff_http_protocol = {
		.name = "http",
		.url_open = http_open,
		.url_read = http_read,
		.url_seek = http_seek,
		.url_close = http_close,
		.url_pre_close = http_pre_close,
		.url_open_retry = http_open_retry,
		.url_read_pause = NULL,
		.url_get_file_handle = network_get_handle,
		.url_get_file_size = network_get_size,
		.url_get_file_pos = network_get_pos,
		.url_seekable = network_seekable,
		.priv_data_size = sizeof(NetContext),
};

NetContext *buildNetContext()
{
	NetContext *net_cxt = (NetContext *)NET_CALLOC(1, sizeof(NetContext));
	if (net_cxt) {
		net_cxt->read_retry_count = READ_RETRY_CNT;
	}
	return net_cxt;
}

// #define NETWORK_TEST
#ifdef NETWORK_TEST
#define TSET_TIME (10)
// #define NO_SSL
#define HTTP_TEST_CHUNK
#define HTTP_TEST_NORMAL
#define HTTP_TEST_SEEK
#define TEST_URL_CHUNKED "http://www.httpwatch.com/httpgallery/chunked/chunkedimage.aspx"
#ifdef NO_SSL
#define TEST_URL "http://listenai-firmware-delivery.oss-cn-beijing.aliyuncs.com/test/X3128.log"
#else
#define TEST_URL "https://listenai-firmware-delivery.oss-cn-beijing.aliyuncs.com/test/X3128.log"
#endif

void main()
{
#ifdef HTTP_TEST_CHUNK
	for (int i = 0; i < TSET_TIME; i++) {
		URLContext url_context = {0};
		NetContext net_cxt = {0};
		url_context.filename = TEST_URL;
		url_context.priv_data = (void *)&(net_cxt);
		url_context.prot = &ff_http_protocol;
		int ret = ff_http_protocol.url_open(&url_context, TEST_URL_CHUNKED, 0);
		LISA_PLY_LOGE(TAG, "ret %d net_cxt filesize  = %ld\n", ret, net_cxt.filesize);
		size_t file_size = net_cxt.filesize;
		size_t read_total_len = 0;
		FILE *fp = fopen("./test.jpeg", "wb");

		while (1) {
			char buffer[4096];
			const int need_read_len = 4096;
			int read_ret = ff_http_protocol.url_read(&url_context, buffer, need_read_len);
			if (read_ret <= 0) break;
			read_total_len += read_ret;

			fwrite(buffer, 1, read_ret, fp);
		}
		fclose(fp);
		ff_http_protocol.url_close(&url_context);
		usleep(200 * 1000);
	}
#endif

#ifdef HTTP_TEST_NORMAL
	for (int i = 0; i < TSET_TIME; i++) {
		URLContext url_context = {0};
		NetContext net_cxt = {0};
		url_context.filename = TEST_URL;
		url_context.priv_data = (void *)&(net_cxt);
		url_context.prot = &ff_http_protocol;
		int ret = ff_http_protocol.url_open(&url_context, TEST_URL, 0);
		LISA_PLY_LOGE(TAG, "ret %d net_cxt filesize  = %ld\n", ret, net_cxt.filesize);
		size_t file_size = net_cxt.filesize;
		size_t read_total_len = 0;
		FILE *fp = fopen("./test.log", "wb");

		while (read_total_len < file_size) {
			char buffer[4096];
			const int need_read_len = MIN(4096, (file_size - read_total_len));
			int read_ret = ff_http_protocol.url_read(&url_context, buffer, need_read_len);
			if (read_ret != need_read_len) {
				LISA_PLY_LOGE(TAG, "read error read_ret %d\n", read_ret);
				break;
			} else {
				read_total_len += need_read_len;
			}
			fwrite(buffer, 1, need_read_len, fp);
		}
		fclose(fp);
		ff_http_protocol.url_close(&url_context);
		usleep(200 * 1000);
	}
#endif

#ifdef HTTP_TEST_SEEK
	for (int i = 0; i < TSET_TIME; i++) {
		URLContext url_context = {0};
		NetContext net_cxt = {0};
		url_context.filename = TEST_URL;
		url_context.priv_data = (void *)&(net_cxt);
		url_context.prot = &ff_http_protocol;
		int ret = ff_http_protocol.url_open(&url_context, TEST_URL, 0);
		LISA_PLY_LOGE(TAG, "ret %d net_cxt filesize  = %ld\n", ret, net_cxt.filesize);
		size_t file_size = MIN(net_cxt.filesize, 102400);
		size_t read_total_len = 0;
		FILE *fp = fopen("./testseek1.txt", "wb");

		char seek_buf[2048];
		ff_http_protocol.url_read(&url_context, seek_buf, 2048);

		fwrite(seek_buf, 1, 2048, fp);

		memset(seek_buf, 0, 2048);
		ff_http_protocol.url_seek(&url_context, 0, net_cxt.filesize - 1);
		ff_http_protocol.url_read(&url_context, seek_buf, 2048);
		read_total_len = 2048;
		while (read_total_len < file_size) {
			char buffer[4096];
			const int need_read_len = MIN(4096, (file_size - read_total_len));
			int read_ret = ff_http_protocol.url_read(&url_context, buffer, need_read_len);
			if (read_ret != need_read_len) {
				LISA_PLY_LOGE(TAG, "read error read_ret %d\n", read_ret);
				break;
			} else {
				read_total_len += need_read_len;
			}
			fwrite(buffer, 1, need_read_len, fp);
		}
		fclose(fp);

		long pos = ff_http_protocol.url_seek(&url_context, 102400, net_cxt.filesize - 1);
		LISA_PLY_LOGE(TAG, "pos = %ld\n", pos);
		file_size = net_cxt.filesize;
		read_total_len = pos;
		FILE *fp2 = fopen("./testseek1.txt", "ab+");

		while (read_total_len < file_size) {
			char buffer[4096];
			const int need_read_len = MIN(4096, (file_size - read_total_len));
			int read_ret = ff_http_protocol.url_read(&url_context, buffer, need_read_len);
			if (read_ret != need_read_len) {
				LISA_PLY_LOGE(TAG, "read error read_ret %d\n", read_ret);
				break;
			} else {
				read_total_len += need_read_len;
			}
			fwrite(buffer, 1, need_read_len, fp2);
		}
		fclose(fp2);
		FILE *fp3 = fopen("./testseek2.txt", "wb+");

		ff_http_protocol.url_seek(&url_context, net_cxt.filesize - 2048, SEEK_END);
		int seek_read_len = ff_http_protocol.url_read(&url_context, seek_buf, 2048);
		LISA_PLY_LOGE(TAG, "seek read ret = %d\n", seek_read_len);
		fwrite(seek_buf, 1, 2048, fp3);
		fclose(fp3);

		FILE *fp4 = fopen("./testseek3.txt", "wb+");
		char test_buffer3[8192];
		ff_http_protocol.url_seek(&url_context, net_cxt.filesize - 8192, SEEK_END);
		int seek_read_len2 = ff_http_protocol.url_read(&url_context, test_buffer3, 8192);
		LISA_PLY_LOGE(TAG, "seek_read_len2 = %d\n", seek_read_len2);
		fwrite(test_buffer3, 1, 8192, fp4);
		fclose(fp4);

		ff_http_protocol.url_close(&url_context);
		usleep(200 * 1000);
	}
#endif
}
#endif
#endif
