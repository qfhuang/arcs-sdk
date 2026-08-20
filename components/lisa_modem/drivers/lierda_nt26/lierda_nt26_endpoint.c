/**
 * @file lierda_nt26_endpoint.c
 * @brief Private LIERDA_NT26 endpoint context implementation
 */

#include "lierda_nt26_endpoint_internal.h"
#include "lierda_nt26_at_cmd.h"
#include "lierda_nt26_netreg.h"
#include "core/modem_probe_utils.h"
#include "drivers/common/modem_socket_config.h"
#include "at_mem.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define TAG "lierda_nt26_endpoint"
#include "lisa_log.h"

#define DEFAULT_INIT_BAUDRATE           921600U
#define DEFAULT_TARGET_BAUDRATE         921600U
#define LIERDA_NT26_RX_HIGH_WATERMARK(bytes) (((bytes) * 5U) / 6U)
#define LIERDA_NT26_RX_LOW_WATERMARK(bytes)  (((bytes) * 4U) / 5U)

/* Apply the NT26 URC buffer threshold once per runtime. */
static bool s_lierda_nt26_sleep_urcthresh_configured;

static bool lierda_nt26_endpoint_ensure_socket_config(lierda_nt26_endpoint_ctx_t *ctx)
{
    char qisde_command[16];
    char qisde_expected[16];
    int qisde_command_length;
    int qisde_expected_length;
    const modem_socket_config_item_t socket_config[] = {
        {"AT+QICFG=\"dataformat\"", LIERDA_NT26_QICFG_DATAFORMAT_CMD,
         LIERDA_NT26_QICFG_DATAFORMAT_EXPECT},
        {"AT+QICFG=\"viewmode\"", "AT+QICFG=\"viewmode\",0", "\"viewmode\",0"},
        {"AT+QISDE?", qisde_command, qisde_expected},
    };

    if (!ctx || !ctx->client) {
        return false;
    }
    qisde_command_length = snprintf(qisde_command, sizeof(qisde_command),
                                    "AT+QISDE=%d", CONFIG_LISA_MODEM_QISDE_MODE);
    qisde_expected_length = snprintf(qisde_expected, sizeof(qisde_expected),
                                     "+QISDE: %d", CONFIG_LISA_MODEM_QISDE_MODE);
    if (qisde_command_length < 0 || qisde_command_length >= (int)sizeof(qisde_command) ||
        qisde_expected_length < 0 || qisde_expected_length >= (int)sizeof(qisde_expected)) {
        return false;
    }

    if (!modem_socket_ensure_config(ctx->client, "LIERDA_NT26", socket_config,
                                    sizeof(socket_config) / sizeof(socket_config[0]))) {
        ctx->status.last_error = LISA_MODEM_ERR_SOCKET_CONFIG_FAILED;
        lisa_modem_status_note_cme(&ctx->status, at_client_get_cme_error(ctx->client));
        return false;
    }

    return true;
}

static void lierda_nt26_endpoint_signal_prefetch(lierda_nt26_endpoint_t *endpoint)
{
    if (!endpoint || !endpoint->ctx || !endpoint->ctx->dispatcher ||
        endpoint->public_sockfd < 0 || endpoint->generation == 0U) {
        return;
    }
    if (!modem_endpoint_runtime_should_pull(&endpoint->runtime)) {
        return;
    }

    (void)modem_dispatcher_mark_rx_ready(endpoint->ctx->dispatcher,
                                         endpoint->public_sockfd,
                                         endpoint->generation);
}

static lierda_nt26_endpoint_t *lierda_nt26_endpoint_get(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id)
{
    if (!ctx) {
        return NULL;
    }

    for (int i = 0; i < LIERDA_NT26_MAX_ENDPOINTS; ++i) {
        if (ctx->endpoints[i].in_use && ctx->endpoints[i].id == endpoint_id) {
            return &ctx->endpoints[i];
        }
    }

    return NULL;
}

static void lierda_nt26_endpoint_urc_handler(const char *command, at_arg_value_t *arguments,
                                        size_t arg_count, void *user_data)
{
    lierda_nt26_endpoint_ctx_t *ctx = (lierda_nt26_endpoint_ctx_t *)user_data;

    if (!ctx || !command) {
        return;
    }

    lierda_nt26_at_cmd_handle_urc(ctx, command, arguments, arg_count);
    lierda_nt26_netreg_handle_modem_urc(ctx, command, arguments, arg_count);
}

static int lierda_nt26_endpoint_instance_init(lierda_nt26_endpoint_ctx_t *ctx, lierda_nt26_endpoint_t *endpoint,
                                         int endpoint_id, int protocol)
{
    if (!ctx || !endpoint) {
        return -1;
    }

    memset(endpoint, 0, sizeof(*endpoint));
    endpoint->id = endpoint_id;
    endpoint->protocol = protocol;
    endpoint->in_use = true;
    endpoint->client = ctx->client;
    endpoint->ctx = ctx;
    endpoint->initialized = true;
    endpoint->blocking = true;
    endpoint->public_sockfd = -1;
    endpoint->send_timeout_ms = LIERDA_NT26_SEND_TIMEOUT_MS;
    endpoint->recv_timeout_ms = LIERDA_NT26_DEFAULT_RECV_TIMEOUT_MS;
    endpoint->pull_timeout_ms = LIERDA_NT26_DEFAULT_PULL_TIMEOUT_MS;
    endpoint->last_qisend_status = -1;
    endpoint->local_port = (uint16_t)(LIERDA_NT26_DEFAULT_UDP_LOCAL_PORT + endpoint_id);
    ring_buf_init(&endpoint->ring_buf, LIERDA_NT26_ENDPOINT_RECV_BUFFER_SIZE, endpoint->recv_buffer_data);
    modem_endpoint_runtime_init(&endpoint->runtime, &endpoint->ring_buf,
                                LIERDA_NT26_RX_HIGH_WATERMARK(LIERDA_NT26_ENDPOINT_RECV_BUFFER_SIZE),
                                LIERDA_NT26_RX_LOW_WATERMARK(LIERDA_NT26_ENDPOINT_RECV_BUFFER_SIZE));
    endpoint->data_sem = xSemaphoreCreateBinary();
    if (!endpoint->data_sem) {
        memset(endpoint, 0, sizeof(*endpoint));
        return -1;
    }
    return 0;
}

static void lierda_nt26_endpoint_instance_deinit(lierda_nt26_endpoint_t *endpoint)
{
    if (!endpoint || !endpoint->initialized) {
        return;
    }

    if (endpoint->data_sem) {
        vSemaphoreDelete(endpoint->data_sem);
    }
    memset(endpoint, 0, sizeof(*endpoint));
}

lierda_nt26_endpoint_ctx_t *lierda_nt26_endpoint_create(at_client_t *client)
{
    lierda_nt26_endpoint_ctx_t *ctx;

    if (!client) {
        return NULL;
    }

    ctx = (lierda_nt26_endpoint_ctx_t *)at_mem_calloc(1, sizeof(*ctx));
    if (!ctx) {
        return NULL;
    }

    ctx->client = client;
    lisa_modem_status_clear(&ctx->status);
    ctx->dns_mutex = xSemaphoreCreateMutex();
    if (!ctx->dns_mutex) {
        at_mem_free(ctx);
        return NULL;
    }

    ctx->urc_node = at_client_register_urc(client, lierda_nt26_endpoint_urc_handler, ctx);
    if (!ctx->urc_node) {
        vSemaphoreDelete(ctx->dns_mutex);
        at_mem_free(ctx);
        return NULL;
    }

    return ctx;
}

bool lierda_nt26_endpoint_init(lierda_nt26_endpoint_ctx_t *ctx)
{
    uint32_t current_baud = 0;

    if (!ctx || ctx->initialized) {
        return false;
    }

    LISA_LOGI(TAG, "Initializing LIERDA_NT26 endpoint context...");

    if (at_client_uart_get_baudrate(ctx->client, &current_baud)) {
        if (current_baud != DEFAULT_TARGET_BAUDRATE) {
            if (!at_client_uart_baudrate_adapt(ctx->client,
                                               current_baud,
                                               DEFAULT_TARGET_BAUDRATE)) {
                LISA_LOGE(TAG, "Baudrate adaptation failed");
                ctx->status.last_error = LISA_MODEM_ERR_UART_BAUD_ADAPT_FAILED;
                lisa_modem_status_note_cme(&ctx->status, at_client_get_cme_error(ctx->client));
                return false;
            }
        } else {
            LISA_LOGI(TAG, "UART already synced at target baudrate=%u", current_baud);
        }
    } else {
        if (!at_client_uart_baudrate_adapt(ctx->client,
                                           DEFAULT_INIT_BAUDRATE,
                                           DEFAULT_TARGET_BAUDRATE)) {
            LISA_LOGE(TAG, "Baudrate adaptation failed");
            ctx->status.last_error = LISA_MODEM_ERR_UART_BAUD_ADAPT_FAILED;
            lisa_modem_status_note_cme(&ctx->status, at_client_get_cme_error(ctx->client));
            return false;
        }
    }

    if (!lierda_nt26_endpoint_ensure_socket_config(ctx)) {
        return false;
    }
    if (NETWORK_STATUS_READY != lierda_nt26_netreg_network_check(ctx)) {
        LISA_LOGE(TAG, "4G socket data plane is not ready");
        if (ctx->status.last_error == LISA_MODEM_ERR_NOT_INITIALIZED) {
            ctx->status.last_error = LISA_MODEM_ERR_NETWORK_REGISTER_FAILED;
        }
        return false;
    }

    ctx->initialized = true;
    ctx->status.last_error = LISA_MODEM_ERR_READY;
    LISA_LOGI(TAG, "LIERDA_NT26 endpoint context initialized successfully");
    return true;
}

void lierda_nt26_endpoint_shutdown(lierda_nt26_endpoint_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) {
        return;
    }

    for (int i = 0; i < LIERDA_NT26_MAX_ENDPOINTS; ++i) {
        if (ctx->endpoints[i].in_use) {
            (void)lierda_nt26_endpoint_close(ctx, ctx->endpoints[i].id);
        }
    }

    ctx->initialized = false;
}

void lierda_nt26_endpoint_destroy(lierda_nt26_endpoint_ctx_t *ctx)
{
    if (!ctx) {
        return;
    }

    lierda_nt26_endpoint_shutdown(ctx);

    if (ctx->urc_node) {
        at_client_unregister_urc(ctx->client, ctx->urc_node);
    }
    if (ctx->dns_mutex) {
        vSemaphoreDelete(ctx->dns_mutex);
    }

    at_mem_free(ctx);
}

bool lierda_nt26_endpoint_dns_resolve(lierda_nt26_endpoint_ctx_t *ctx, const char *domain, char *ip_addr, size_t size)
{
    return lierda_nt26_netreg_dns_resolve(ctx, domain, ip_addr, size);
}

static bool lierda_nt26_endpoint_copy_identifier(const char *response, char *out, size_t size)
{
    const char *p;
    size_t len = 0U;

    if (!response || !out || size == 0U) {
        return false;
    }
    out[0] = '\0';

    p = strchr(response, ':');
    p = p ? (p + 1) : response;
    while (*p && (*p < '0' || *p > '9')) {
        p++;
    }
    while (p[len] >= '0' && p[len] <= '9') {
        len++;
    }
    if (len == 0U || len >= size) {
        return false;
    }

    memcpy(out, p, len);
    out[len] = '\0';
    return true;
}

static bool lierda_nt26_endpoint_query_identifier(lierda_nt26_endpoint_ctx_t *ctx, const char *command,
                                             char *out, size_t size)
{
    char response[96] = {0};

    if (!ctx || !command || !out || size == 0U) {
        return false;
    }
    out[0] = '\0';

    if (!at_client_exec_text_cmd(ctx->client, command, response, sizeof(response), 1000U)) {
        return false;
    }

    return lierda_nt26_endpoint_copy_identifier(response, out, size);
}

bool lierda_nt26_endpoint_get_imei(lierda_nt26_endpoint_ctx_t *ctx, char *imei, size_t size)
{
    return lierda_nt26_endpoint_query_identifier(ctx, "AT+CGSN", imei, size) ||
           lierda_nt26_endpoint_query_identifier(ctx, "AT+CGSN=1", imei, size);
}

bool lierda_nt26_endpoint_get_iccid(lierda_nt26_endpoint_ctx_t *ctx, char *iccid, size_t size)
{
    return lierda_nt26_endpoint_query_identifier(ctx, "AT+QCCID", iccid, size) ||
           lierda_nt26_endpoint_query_identifier(ctx, "AT+ICCID", iccid, size);
}

typedef struct {
    int *rssi;
    int *ber;
} lierda_nt26_csq_out_t;

static bool lierda_nt26_endpoint_parse_csq(at_arg_value_t *args, size_t count, void *user_data)
{
    lierda_nt26_csq_out_t *out = (lierda_nt26_csq_out_t *)user_data;

    if (!out || !out->rssi || !out->ber ||
        count < 2 || args[0].type != AT_ARG_TYPE_INT || args[1].type != AT_ARG_TYPE_INT) {
        return false;
    }

    *out->rssi = args[0].data.int_val;
    *out->ber = args[1].data.int_val;
    return true;
}

bool lierda_nt26_endpoint_get_signal_quality(lierda_nt26_endpoint_ctx_t *ctx, int *rssi, int *ber)
{
    lierda_nt26_csq_out_t out = { rssi, ber };

    if (!ctx || !rssi || !ber) {
        return false;
    }

    *rssi = 99;
    *ber = 99;
    return at_client_exec_cmd(ctx->client, &(at_cmd_desc_t){
        .cmd = "AT+CSQ", .expect_urc = "CSQ",
        .parse = lierda_nt26_endpoint_parse_csq, .timeout_ms = 1000U,
    }, &out);
}

int lierda_nt26_endpoint_open(lierda_nt26_endpoint_ctx_t *ctx, int domain, int protocol)
{
    if (!ctx || domain != AF_INET) {
        return -1;
    }
    if (protocol != IPPROTO_TCP && protocol != IPPROTO_UDP) {
        return -1;
    }

    for (int i = 0; i < LIERDA_NT26_MAX_ENDPOINTS; ++i) {
        if (ctx->endpoints[i].in_use) {
            continue;
        }

        if (lierda_nt26_endpoint_instance_init(ctx, &ctx->endpoints[i], i, protocol) != 0) {
            return -1;
        }

        return ctx->endpoints[i].id;
    }

    return -1;
}

bool lierda_nt26_endpoint_connect(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id, const char *host, uint16_t port)
{
    lierda_nt26_endpoint_t *endpoint = lierda_nt26_endpoint_get(ctx, endpoint_id);
    bool connected;

    if (!endpoint || !endpoint->in_use || !host) {
        errno = EINVAL;
        return false;
    }

    connected = lierda_nt26_at_cmd_connect(endpoint, host, port);
    if (!connected && ctx) {
        ctx->status.last_error = lisa_modem_cme_may_indicate_traffic_exceeded(endpoint->last_error)
                               ? LISA_MODEM_ERR_TRAFFIC_EXCEEDED
                               : LISA_MODEM_ERR_AT_COMMAND_FAILED;
        if (errno == 0) {
            errno = endpoint->socket_errno > 0 ? endpoint->socket_errno : EIO;
        }
    }
    return connected;
}

int lierda_nt26_endpoint_close(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id)
{
    lierda_nt26_endpoint_t *endpoint = lierda_nt26_endpoint_get(ctx, endpoint_id);

    if (!endpoint || !endpoint->in_use) {
        return -1;
    }

    (void)lierda_nt26_at_cmd_disconnect(endpoint);
    lierda_nt26_endpoint_instance_deinit(endpoint);
    return 0;
}

int lierda_nt26_endpoint_send(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id,
                         const void *data, size_t length, uint32_t timeout_ms,
                         const char *host, uint16_t port)
{
    lierda_nt26_endpoint_t *endpoint = lierda_nt26_endpoint_get(ctx, endpoint_id);

    if (!endpoint || !endpoint->in_use || !data || length == 0) {
        errno = EINVAL;
        return -1;
    }

    endpoint->send_timeout_ms = timeout_ms;
    if (endpoint->protocol == IPPROTO_UDP) {
        if (host) {
            int ret = lierda_nt26_at_cmd_send(endpoint, data, length, host, port);
            if (ret < 0 && ctx) {
                ctx->status.last_error = lisa_modem_cme_may_indicate_traffic_exceeded(endpoint->last_error)
                                       ? LISA_MODEM_ERR_TRAFFIC_EXCEEDED
                                       : LISA_MODEM_ERR_AT_COMMAND_FAILED;
            }
            return ret;
        }
        if (!endpoint->udp_peer.valid) {
            errno = ENOTCONN;
            return -1;
        }
        int ret = lierda_nt26_at_cmd_send(endpoint, data, length,
                                     endpoint->udp_peer.addr.host, endpoint->udp_peer.addr.port);
        if (ret < 0 && ctx) {
            ctx->status.last_error = lisa_modem_cme_may_indicate_traffic_exceeded(endpoint->last_error)
                                   ? LISA_MODEM_ERR_TRAFFIC_EXCEEDED
                                   : LISA_MODEM_ERR_AT_COMMAND_FAILED;
        }
        return ret;
    }

    int ret = lierda_nt26_at_cmd_send(endpoint, data, length, NULL, 0);
    if (ret < 0 && ctx) {
        ctx->status.last_error = lisa_modem_cme_may_indicate_traffic_exceeded(endpoint->last_error)
                               ? LISA_MODEM_ERR_TRAFFIC_EXCEEDED
                               : LISA_MODEM_ERR_AT_COMMAND_FAILED;
    }
    return ret;
}

int lierda_nt26_endpoint_recv(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id,
                         void *buffer, size_t length, uint32_t timeout_ms,
                         modem_addr_t *from)
{
    lierda_nt26_endpoint_t *endpoint = lierda_nt26_endpoint_get(ctx, endpoint_id);
    int ret;

    (void)ctx;

    if (!endpoint || !endpoint->in_use || !buffer || length == 0) {
        errno = EAGAIN;
        return -1;
    }
    if (endpoint->protocol == IPPROTO_TCP && !endpoint->connected &&
        ring_buf_size_get(&endpoint->ring_buf) == 0U) {
        errno = endpoint->socket_errno > 0 ? endpoint->socket_errno : ENOTCONN;
        return -1;
    }

    if (from) {
        memset(from, 0, sizeof(*from));
    }

    ret = modem_runtime_recv_ring(&endpoint->ring_buf, (char *)buffer, length,
                                  timeout_ms, endpoint->data_sem,
                                  NULL, NULL);
    if (ret > 0) {
        if (modem_endpoint_runtime_note_read(&endpoint->runtime)) {
            lierda_nt26_endpoint_signal_prefetch(endpoint);
        }
    }
    if (ret < 0) {
        errno = endpoint->protocol == IPPROTO_TCP && !endpoint->connected && endpoint->socket_errno > 0
              ? endpoint->socket_errno
              : EAGAIN;
    } else if (ret > 0 && endpoint->protocol == IPPROTO_UDP) {
        if (from && endpoint->udp_last_source.valid) {
            *from = endpoint->udp_last_source.addr;
        }
        endpoint->udp_last_source.valid = false;
    }
    return ret;
}

int lierda_nt26_endpoint_set_timeout(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id,
                                bool is_send, uint32_t timeout_ms)
{
    lierda_nt26_endpoint_t *endpoint = lierda_nt26_endpoint_get(ctx, endpoint_id);

    if (!endpoint || !endpoint->in_use) {
        return -1;
    }

    if (is_send) {
        endpoint->send_timeout_ms = timeout_ms;
    } else {
        endpoint->recv_timeout_ms = timeout_ms;
    }
    return 0;
}

int lierda_nt26_endpoint_set_nonblock(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id, bool nonblock)
{
    lierda_nt26_endpoint_t *endpoint = lierda_nt26_endpoint_get(ctx, endpoint_id);

    if (!endpoint || !endpoint->in_use) {
        return -1;
    }

    endpoint->blocking = !nonblock;
    endpoint->recv_timeout_ms = endpoint->blocking ? LIERDA_NT26_DEFAULT_RECV_TIMEOUT_MS : 0;
    return 0;
}

int lierda_nt26_endpoint_set_tls(lierda_nt26_endpoint_ctx_t *ctx, int endpoint_id, bool enabled)
{
    lierda_nt26_endpoint_t *endpoint = lierda_nt26_endpoint_get(ctx, endpoint_id);

    if (!endpoint || !endpoint->in_use || endpoint->protocol != IPPROTO_TCP || enabled) {
        return -1;
    }

    endpoint->is_tls = false;
    return 0;
}

static bool lierda_nt26_endpoint_driver_probe(at_client_t *client, modem_probe_result_t *result)
{
    return modem_probe_common(client, result, "lierda_nt26", "NT26");
}

static void *lierda_nt26_endpoint_driver_create(at_client_t *client)
{
    return lierda_nt26_endpoint_create(client);
}

static void lierda_nt26_endpoint_driver_destroy(void *driver_ctx)
{
    lierda_nt26_endpoint_destroy((lierda_nt26_endpoint_ctx_t *)driver_ctx);
}

static bool lierda_nt26_endpoint_driver_init(void *driver_ctx)
{
    return driver_ctx ? lierda_nt26_endpoint_init((lierda_nt26_endpoint_ctx_t *)driver_ctx) : false;
}

static bool lierda_nt26_endpoint_driver_init_control(void *driver_ctx)
{
    lierda_nt26_endpoint_ctx_t *ctx = (lierda_nt26_endpoint_ctx_t *)driver_ctx;

    if (!ctx || !ctx->client || ctx->initialized) {
        return false;
    }
    if (!at_client_send_cmd(ctx->client, "AT", 3000U, true) ||
        !at_client_send_cmd(ctx->client, "ATE0", 3000U, true)) {
        ctx->status.last_error = LISA_MODEM_ERR_DRIVER_INIT_FAILED;
        return false;
    }
    ctx->initialized = true;
    ctx->status.last_error = LISA_MODEM_ERR_READY;
    return true;
}

static bool lierda_nt26_control_sim(void *driver_ctx, modem_control_sim_result_t *result)
{
    lierda_nt26_endpoint_ctx_t *ctx = (lierda_nt26_endpoint_ctx_t *)driver_ctx;
    char response[128] = {0};
    int cme;

    if (!ctx || !ctx->client || !result) return false;
    result->state = MODEM_CONTROL_SIM_UNKNOWN;
    result->cme_code = 0;
    if (at_client_exec_text_cmd(ctx->client, "AT+CPIN?", response, sizeof(response), 3000U)) {
        if (strstr(response, "READY")) result->state = MODEM_CONTROL_SIM_READY;
        else if (strstr(response, "NOT INSERTED") || strstr(response, "NOT_INSERTED")) result->state = MODEM_CONTROL_SIM_NOT_INSERTED;
        else if (strstr(response, "PIN") || strstr(response, "PUK")) result->state = MODEM_CONTROL_SIM_PIN_REQUIRED;
        else result->state = MODEM_CONTROL_SIM_ERROR;
        return true;
    }
    cme = at_client_get_cme_error(ctx->client);
    result->cme_code = cme;
    result->state = cme == 10 ? MODEM_CONTROL_SIM_NOT_INSERTED :
                    cme == 14 ? MODEM_CONTROL_SIM_BUSY : MODEM_CONTROL_SIM_UNKNOWN;
    return false;
}

static bool lierda_nt26_control_registration(void *driver_ctx,
                                             modem_control_registration_result_t *result)
{
    lierda_nt26_endpoint_ctx_t *ctx = (lierda_nt26_endpoint_ctx_t *)driver_ctx;
    char response[128] = {0};
    const char *line;
    int first, second;

    if (!ctx || !ctx->client || !result) return false;
    result->state = MODEM_CONTROL_REG_UNKNOWN;
    result->raw_stat = -1;
    if (!at_client_exec_text_cmd(ctx->client, "AT+CEREG?", response, sizeof(response), 3000U) &&
        !at_client_exec_text_cmd(ctx->client, "AT+CREG?", response, sizeof(response), 3000U)) return false;
    line = strchr(response, ':');
    if (!line) return false;
    {
        int parsed = sscanf(line + 1, " %d,%d", &first, &second);

        if (parsed < 1 || (strchr(line + 1, ',') != NULL && parsed < 2)) return false;
    }
    result->raw_stat = (strchr(line + 1, ',') != NULL) ? second : first;
    switch (result->raw_stat) {
    case 0: result->state = MODEM_CONTROL_REG_NOT_REGISTERED; break;
    case 1: result->state = MODEM_CONTROL_REG_REGISTERED_HOME; break;
    case 2: result->state = MODEM_CONTROL_REG_SEARCHING; break;
    case 3: result->state = MODEM_CONTROL_REG_DENIED; break;
    case 5: result->state = MODEM_CONTROL_REG_REGISTERED_ROAMING; break;
    default: result->state = MODEM_CONTROL_REG_UNKNOWN; break;
    }
    return true;
}

static bool lierda_nt26_control_sleep(void *driver_ctx)
{
    lierda_nt26_endpoint_ctx_t *ctx = (lierda_nt26_endpoint_ctx_t *)driver_ctx;
    char urc_thresh_command[48];
    char urc_delay_command[48];
    char urc_ri_other_command[64];
    int urc_thresh_length;
    int urc_delay_length;
    int urc_ri_other_length;

    if (!ctx || !ctx->client) {
        return false;
    }
    if (!s_lierda_nt26_sleep_urcthresh_configured) {
        urc_thresh_length = snprintf(urc_thresh_command, sizeof(urc_thresh_command),
                                     "AT+QICFG=\"buff/urcthresh\",%u",
                                     (unsigned int)CONFIG_LISA_MODEM_LIERDA_NT26_URC_THRESH);
        if (urc_thresh_length < 0 || urc_thresh_length >= (int)sizeof(urc_thresh_command)) {
            return false;
        }
    }
    urc_delay_length = snprintf(urc_delay_command, sizeof(urc_delay_command),
                                "AT+QCFG=\"urc/delay\",%d",
                                CONFIG_LISA_MODEM_URC_DELAY_MS);
    urc_ri_other_length = snprintf(urc_ri_other_command, sizeof(urc_ri_other_command),
                                   "AT+QCFG=\"urc/ri/other\",\"pulse\",%d,1",
                                   CONFIG_LISA_MODEM_URC_RI_OTHER_PULSE_MS);
    if (urc_delay_length < 0 || urc_delay_length >= (int)sizeof(urc_delay_command) ||
        urc_ri_other_length < 0 ||
        urc_ri_other_length >= (int)sizeof(urc_ri_other_command)) {
        return false;
    }
    if (!at_client_send_cmd(ctx->client, "AT+QCFG=\"risignaltype\",\"physical\"", 3000U, true)) {
        return false;
    }
    if (!s_lierda_nt26_sleep_urcthresh_configured) {
        if (!at_client_send_cmd(ctx->client, urc_thresh_command, 3000U, true)) {
            return false;
        }
        s_lierda_nt26_sleep_urcthresh_configured = true;
    }
    if (!at_client_send_cmd(ctx->client, urc_delay_command, 3000U, true)) {
        return false;
    }
    if (!at_client_send_cmd(ctx->client, urc_ri_other_command, 3000U, true)) {
        return false;
    }
    if (!at_client_send_cmd(ctx->client, "AT+QSCLK=1", 3000U, true)) {
        return false;
    }
    return true;
}

static bool lierda_nt26_control_wakeup(void *driver_ctx)
{
    lierda_nt26_endpoint_ctx_t *ctx = (lierda_nt26_endpoint_ctx_t *)driver_ctx;
    return ctx && ctx->client && at_client_send_cmd(ctx->client, "AT+QSCLK=0", 3000U, true);
}

static bool lierda_nt26_control_copy_version(const char *response, char *version, size_t size)
{
    const char *line = response;

    if (!response || !version || size == 0U) {
        return false;
    }

    while (*line != '\0') {
        const char *end = strpbrk(line, "\r\n");
        const char *value = line;
        size_t length = end ? (size_t)(end - line) : strlen(line);

        while (length > 0U && (*value == ' ' || *value == '\t')) {
            ++value;
            --length;
        }
        while (length > 0U && (value[length - 1U] == ' ' || value[length - 1U] == '\t')) {
            --length;
        }
        if (length >= 6U && strncmp(value, "+CGMR:", 6U) == 0) {
            value += 6U;
            length -= 6U;
            while (length > 0U && (*value == ' ' || *value == '\t')) {
                ++value;
                --length;
            }
            while (length > 0U && (value[length - 1U] == ' ' || value[length - 1U] == '\t')) {
                --length;
            }
        }
        if (length > 0U && !(length == 2U && strncmp(value, "OK", 2U) == 0) &&
            !(length == 5U && strncmp(value, "ERROR", 5U) == 0) &&
            !(length == 6U && strncmp(value, "AT+CGMR", 6U) == 0)) {
            if (length >= size) {
                return false;
            }
            memcpy(version, value, length);
            version[length] = '\0';
            return true;
        }
        line = end ? end + 1 : line + strlen(line);
    }

    return false;
}

static bool lierda_nt26_control_version(void *driver_ctx, char *version, size_t size)
{
    lierda_nt26_endpoint_ctx_t *ctx = (lierda_nt26_endpoint_ctx_t *)driver_ctx;
    char response[128] = {0};

    return ctx && ctx->client && version && size > 0U &&
           at_client_exec_text_cmd(ctx->client, "AT+CGMR", response, sizeof(response), 3000U) &&
           lierda_nt26_control_copy_version(response, version, size);
}

static bool lierda_nt26_control_ensure_socket_data_plane(void *driver_ctx)
{
    lierda_nt26_endpoint_ctx_t *ctx = (lierda_nt26_endpoint_ctx_t *)driver_ctx;

    if (!lierda_nt26_endpoint_ensure_socket_config(ctx)) {
        return false;
    }
    if (lierda_nt26_netreg_sync_active_pdp(ctx) != NETWORK_STATUS_READY) {
        LISA_LOGW(TAG, "Externally managed LIERDA_NT26 PDP is not ready for AT sockets");
        return false;
    }
    LISA_LOGI(TAG, "LIERDA_NT26 socket data plane ready, cid=%u",
              (unsigned int)ctx->active_pdp_cid);
    return true;
}

static const modem_control_ops_t s_lierda_nt26_control_ops = {
    .ensure_socket_data_plane = lierda_nt26_control_ensure_socket_data_plane,
    .configure_sleep = lierda_nt26_control_sleep,
    .configure_wakeup = lierda_nt26_control_wakeup,
    .query_sim = lierda_nt26_control_sim,
    .query_registration = lierda_nt26_control_registration,
    .get_firmware_version = lierda_nt26_control_version,
};

static void lierda_nt26_endpoint_driver_deinit(void *driver_ctx)
{
    if (driver_ctx) {
        lierda_nt26_endpoint_shutdown((lierda_nt26_endpoint_ctx_t *)driver_ctx);
    }
}

static void lierda_nt26_endpoint_driver_attach_dispatcher(void *driver_ctx, modem_dispatcher_t *dispatcher)
{
    lierda_nt26_endpoint_ctx_t *ctx = (lierda_nt26_endpoint_ctx_t *)driver_ctx;

    if (ctx) {
        ctx->dispatcher = dispatcher;
    }
}

static void lierda_nt26_endpoint_driver_bind_socket(void *driver_ctx, int driver_endpoint_id,
                                               int sockfd, uint32_t generation)
{
    lierda_nt26_endpoint_t *endpoint = lierda_nt26_endpoint_get((lierda_nt26_endpoint_ctx_t *)driver_ctx, driver_endpoint_id);

    if (!endpoint) {
        return;
    }

    endpoint->public_sockfd = sockfd;
    endpoint->generation = generation;
}

static bool lierda_nt26_endpoint_driver_dns_resolve(void *driver_ctx, const char *domain, char *ip_addr, size_t size)
{
    return driver_ctx
         ? lierda_nt26_endpoint_dns_resolve((lierda_nt26_endpoint_ctx_t *)driver_ctx, domain, ip_addr, size)
         : false;
}

static bool lierda_nt26_endpoint_driver_get_imei(void *driver_ctx, char *imei, size_t size)
{
    return driver_ctx ? lierda_nt26_endpoint_get_imei((lierda_nt26_endpoint_ctx_t *)driver_ctx, imei, size) : false;
}

static bool lierda_nt26_endpoint_driver_get_iccid(void *driver_ctx, char *iccid, size_t size)
{
    return driver_ctx ? lierda_nt26_endpoint_get_iccid((lierda_nt26_endpoint_ctx_t *)driver_ctx, iccid, size) : false;
}

static bool lierda_nt26_endpoint_driver_get_signal_quality(void *driver_ctx, int *rssi, int *ber)
{
    return driver_ctx
         ? lierda_nt26_endpoint_get_signal_quality((lierda_nt26_endpoint_ctx_t *)driver_ctx, rssi, ber)
         : false;
}

static int lierda_nt26_endpoint_driver_open(void *driver_ctx, int domain, int protocol)
{
    return driver_ctx ? lierda_nt26_endpoint_open((lierda_nt26_endpoint_ctx_t *)driver_ctx, domain, protocol) : -1;
}

static int lierda_nt26_endpoint_driver_connect(void *driver_ctx, int driver_endpoint_id, const modem_addr_t *addr)
{
    return driver_ctx && addr
         ? (lierda_nt26_endpoint_connect((lierda_nt26_endpoint_ctx_t *)driver_ctx,
                                    driver_endpoint_id, addr->host, addr->port) ? 0 : -1)
         : -1;
}

static int lierda_nt26_endpoint_driver_close(void *driver_ctx, int driver_endpoint_id)
{
    return driver_ctx ? lierda_nt26_endpoint_close((lierda_nt26_endpoint_ctx_t *)driver_ctx, driver_endpoint_id) : -1;
}

static int lierda_nt26_endpoint_driver_send(void *driver_ctx, int driver_endpoint_id,
                                       const void *data, size_t length, uint32_t timeout_ms,
                                       const modem_addr_t *to)
{
    return driver_ctx
         ? lierda_nt26_endpoint_send((lierda_nt26_endpoint_ctx_t *)driver_ctx, driver_endpoint_id, data, length,
                                timeout_ms, to ? to->host : NULL, to ? to->port : 0)
         : -1;
}

static int lierda_nt26_endpoint_driver_send_chunk(void *driver_ctx, int driver_endpoint_id,
                                             const void *data, size_t length, uint32_t timeout_ms,
                                             const modem_addr_t *to)
{
    lierda_nt26_endpoint_t *endpoint = lierda_nt26_endpoint_get((lierda_nt26_endpoint_ctx_t *)driver_ctx, driver_endpoint_id);

    if (!endpoint || !endpoint->in_use || !data || length == 0U) {
        return -1;
    }

    endpoint->send_timeout_ms = timeout_ms;
    if (endpoint->protocol == IPPROTO_UDP) {
        const char *host = to ? to->host : NULL;
        uint16_t port = to ? to->port : 0U;

        if (!host) {
            if (!endpoint->udp_peer.valid) {
                errno = ENOTCONN;
                return -1;
            }
            host = endpoint->udp_peer.addr.host;
            port = endpoint->udp_peer.addr.port;
        }

        endpoint->udp_peer.valid = true;
        endpoint->udp_peer.addr.family = AF_INET;
        strncpy(endpoint->udp_peer.addr.host, host, sizeof(endpoint->udp_peer.addr.host) - 1U);
        endpoint->udp_peer.addr.host[sizeof(endpoint->udp_peer.addr.host) - 1U] = '\0';
        endpoint->udp_peer.addr.port = port;
        return lierda_nt26_at_cmd_send_chunk(endpoint, data, length, host, port);
    }

    return lierda_nt26_at_cmd_send_chunk(endpoint, data, length, NULL, 0U);
}

static int lierda_nt26_endpoint_driver_recv(void *driver_ctx, int driver_endpoint_id,
                                       void *buffer, size_t length, uint32_t timeout_ms,
                                       modem_addr_t *from)
{
    return driver_ctx
         ? lierda_nt26_endpoint_recv((lierda_nt26_endpoint_ctx_t *)driver_ctx, driver_endpoint_id, buffer, length,
                                timeout_ms, from)
         : -1;
}

static int lierda_nt26_endpoint_driver_pull_rx(void *driver_ctx, int driver_endpoint_id)
{
    lierda_nt26_endpoint_t *endpoint = lierda_nt26_endpoint_get((lierda_nt26_endpoint_ctx_t *)driver_ctx, driver_endpoint_id);
    int ret;

    if (!endpoint || !endpoint->initialized) {
        return -1;
    }
    if (!modem_endpoint_runtime_should_pull(&endpoint->runtime)) {
        return 0;
    }

    ret = lierda_nt26_at_cmd_prefetch(endpoint);
    if (ret < 0) {
        return -1;
    }

    return modem_endpoint_runtime_should_pull(&endpoint->runtime) ? 1 : 0;
}

static int lierda_nt26_endpoint_driver_set_timeout(void *driver_ctx, int driver_endpoint_id,
                                              bool is_send, uint32_t timeout_ms)
{
    return driver_ctx
         ? lierda_nt26_endpoint_set_timeout((lierda_nt26_endpoint_ctx_t *)driver_ctx,
                                       driver_endpoint_id, is_send, timeout_ms)
         : -1;
}

static int lierda_nt26_endpoint_driver_set_nonblock(void *driver_ctx, int driver_endpoint_id, bool nonblock)
{
    return driver_ctx
         ? lierda_nt26_endpoint_set_nonblock((lierda_nt26_endpoint_ctx_t *)driver_ctx,
                                        driver_endpoint_id, nonblock)
         : -1;
}

static int lierda_nt26_endpoint_driver_set_tls(void *driver_ctx, int driver_endpoint_id, bool enabled)
{
    return driver_ctx
         ? lierda_nt26_endpoint_set_tls((lierda_nt26_endpoint_ctx_t *)driver_ctx,
                                   driver_endpoint_id, enabled)
         : -1;
}

static void lierda_nt26_endpoint_driver_get_status(void *driver_ctx, lisa_modem_status_t *status)
{
    lierda_nt26_endpoint_ctx_t *ctx = (lierda_nt26_endpoint_ctx_t *)driver_ctx;

    if (!ctx || !status) {
        return;
    }

    *status = ctx->status;
}

static const modem_driver_ops_t s_lierda_nt26_driver_ops = {
    .name = "lierda_nt26",
    .caps = {
        .max_bearers = 1,
        .max_endpoints = 6,
        .max_tls_profiles = 1,
        .max_tx_chunk = 1460,
        .max_rx_pull = LIERDA_NT26_QIRD_TCP_CHUNK_SIZE,
        .rx_mode = MODEM_RX_MODE_HYBRID,
        .tx_mode = MODEM_TX_MODE_PROMPT_RAW,
        .supports_listener = false,
        .supports_udp_service = true,
        .supports_tls_profile_reuse = true,
        .supports_sendto_without_reconnect = true,
        .supports_access_mode_cached = true,
        .supports_access_mode_direct = false,
        .supports_access_mode_transparent = false,
        .supports_service_http = true,
        .supports_service_mqtt = false,
        .supports_ipv6 = false,
        .supports_multi_bearer = false,
        .needs_connect_before_udp_send = false,
        .supports_sleep_urc = true,
    },
    .probe = lierda_nt26_endpoint_driver_probe,
    .create = lierda_nt26_endpoint_driver_create,
    .destroy = lierda_nt26_endpoint_driver_destroy,
    .init = lierda_nt26_endpoint_driver_init,
    .init_control = lierda_nt26_endpoint_driver_init_control,
    .deinit = lierda_nt26_endpoint_driver_deinit,
    .attach_dispatcher = lierda_nt26_endpoint_driver_attach_dispatcher,
    .bind_socket = lierda_nt26_endpoint_driver_bind_socket,
    .get_status = lierda_nt26_endpoint_driver_get_status,
    .dns_resolve = lierda_nt26_endpoint_driver_dns_resolve,
    .get_imei = lierda_nt26_endpoint_driver_get_imei,
    .get_iccid = lierda_nt26_endpoint_driver_get_iccid,
    .get_signal_quality = lierda_nt26_endpoint_driver_get_signal_quality,
    .control = &s_lierda_nt26_control_ops,
    .open_fn = lierda_nt26_endpoint_driver_open,
    .connect_fn = lierda_nt26_endpoint_driver_connect,
    .close_fn = lierda_nt26_endpoint_driver_close,
    .send_fn = lierda_nt26_endpoint_driver_send,
    .send_chunk = lierda_nt26_endpoint_driver_send_chunk,
    .recv_fn = lierda_nt26_endpoint_driver_recv,
    .pull_rx = lierda_nt26_endpoint_driver_pull_rx,
    .set_timeout = lierda_nt26_endpoint_driver_set_timeout,
    .set_nonblock = lierda_nt26_endpoint_driver_set_nonblock,
    .set_tls = lierda_nt26_endpoint_driver_set_tls,
};

const modem_driver_ops_t *lierda_nt26_endpoint_get_ops(void)
{
    return &s_lierda_nt26_driver_ops;
}
