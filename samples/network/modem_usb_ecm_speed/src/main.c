/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "4g.ecm.speed"
#include <lisa_log.h>

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "lwip/tcpip.h"

#include "modem_usb_ecm_backend.h"

#define SPEEDTEST_URL_CUSTOMER \
    "http://test-qiniu-oss1.phone580.net/fzs-box/rk3308ota/music/yiqiannianyihou.mp3"

#define SPEEDTEST_RECV_BUF_SIZE            (16U * 1024U)
#define SPEEDTEST_HEADER_BUF_SIZE          (2U * 1024U)
#define SPEEDTEST_SEND_TIMEOUT_MS          10000U
#define SPEEDTEST_RECV_TIMEOUT_MS          30000U
#define SPEEDTEST_PROGRESS_LOG_INTERVAL_MS 1000U
#define SPEEDTEST_LWIP_INIT_TIMEOUT_MS     5000U

typedef struct {
    const char *name;
    const char *url;
} speedtest_target_t;

typedef struct {
    char host[128];
    char path[512];
    uint16_t port;
} speedtest_url_info_t;

static uint32_t speedtest_now_ms(void)
{
    return xTaskGetTickCount() * portTICK_PERIOD_MS;
}

static void speedtest_lwip_init_done(void *arg)
{
    (void)xSemaphoreGive((SemaphoreHandle_t)arg);
}

static bool speedtest_lwip_init(void)
{
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    bool ready;

    if (done == NULL) {
        LISA_LOGE(LOG_TAG, "create lwIP init semaphore failed");
        return false;
    }

    tcpip_init(speedtest_lwip_init_done, done);
    ready = xSemaphoreTake(done,
                           pdMS_TO_TICKS(SPEEDTEST_LWIP_INIT_TIMEOUT_MS)) == pdTRUE;
    if (!ready) {
        /* The delayed lwIP callback may still give this semaphore. */
        LISA_LOGE(LOG_TAG, "timed out waiting for lwIP initialization");
        return false;
    }
    vSemaphoreDelete(done);

    LISA_LOGI(LOG_TAG, "lwIP core initialized");
    return true;
}

static bool ascii_equal_ci(char a, char b)
{
    if (a >= 'A' && a <= 'Z') {
        a = (char)(a - 'A' + 'a');
    }
    if (b >= 'A' && b <= 'Z') {
        b = (char)(b - 'A' + 'a');
    }
    return a == b;
}

static bool ascii_starts_with_ci(const char *text, size_t text_len,
                                 const char *prefix)
{
    size_t prefix_len = strlen(prefix);

    if (text_len < prefix_len) {
        return false;
    }
    for (size_t i = 0; i < prefix_len; ++i) {
        if (!ascii_equal_ci(text[i], prefix[i])) {
            return false;
        }
    }
    return true;
}

static bool speedtest_parse_url(const char *url, speedtest_url_info_t *info)
{
    const char *host_start;
    const char *host_end;
    const char *path_start;
    const char *colon;
    size_t host_len;

    if (url == NULL || info == NULL || strncmp(url, "http://", 7U) != 0) {
        return false;
    }

    memset(info, 0, sizeof(*info));
    info->port = 80U;
    host_start = url + 7U;
    path_start = strchr(host_start, '/');
    host_end = path_start != NULL ? path_start : url + strlen(url);
    colon = memchr(host_start, ':', (size_t)(host_end - host_start));

    if (colon != NULL) {
        char *port_end;
        unsigned long port = strtoul(colon + 1, &port_end, 10);

        if (port_end != host_end || port == 0UL || port > UINT16_MAX) {
            return false;
        }
        info->port = (uint16_t)port;
        host_len = (size_t)(colon - host_start);
    } else {
        host_len = (size_t)(host_end - host_start);
    }

    if (host_len == 0U || host_len >= sizeof(info->host)) {
        return false;
    }
    memcpy(info->host, host_start, host_len);
    info->host[host_len] = '\0';

    if (path_start != NULL) {
        if (strlen(path_start) >= sizeof(info->path)) {
            return false;
        }
        (void)strcpy(info->path, path_start);
    } else {
        (void)strcpy(info->path, "/");
    }
    return true;
}

static bool speedtest_resolve_addr(const speedtest_url_info_t *url,
                                   struct sockaddr_in *addr)
{
    struct addrinfo hints;
    struct addrinfo *result = NULL;
    char service[8];
    int ret;

    if (url == NULL || addr == NULL) {
        return false;
    }

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    (void)snprintf(service, sizeof(service), "%u", url->port);

    LISA_LOGI(LOG_TAG, "Resolving %s", url->host);
    ret = lwip_getaddrinfo(url->host, service, &hints, &result);
    if (ret != 0 || result == NULL || result->ai_addr == NULL ||
        result->ai_addrlen < sizeof(*addr)) {
        LISA_LOGE(LOG_TAG, "DNS resolve failed: host=%s ret=%d", url->host, ret);
        if (result != NULL) {
            lwip_freeaddrinfo(result);
        }
        return false;
    }

    memcpy(addr, result->ai_addr, sizeof(*addr));
    lwip_freeaddrinfo(result);
    return true;
}

static int speedtest_send_all(int socket_fd, const char *data, size_t length)
{
    size_t sent = 0U;

    while (sent < length) {
        int ret = lwip_send(socket_fd, data + sent, length - sent, 0);

        if (ret <= 0) {
            return -1;
        }
        sent += (size_t)ret;
    }
    return 0;
}

static int speedtest_parse_http_status(const char *header)
{
    const char *space = header != NULL ? strchr(header, ' ') : NULL;

    return space != NULL ? atoi(space + 1) : -1;
}

static int speedtest_parse_content_length(const char *header)
{
    const char *line = header;

    while (line != NULL && *line != '\0') {
        const char *next = strstr(line, "\r\n");
        size_t line_len = next != NULL ? (size_t)(next - line) : strlen(line);

        if (ascii_starts_with_ci(line, line_len, "Content-Length:")) {
            const char *value = line + strlen("Content-Length:");
            char *end;
            unsigned long parsed;

            while (value < line + line_len &&
                   (*value == ' ' || *value == '\t')) {
                ++value;
            }
            parsed = strtoul(value, &end, 10);
            if (end == value || end > line + line_len || parsed > INT_MAX) {
                return -1;
            }
            return (int)parsed;
        }
        if (next == NULL) {
            break;
        }
        line = next + 2;
    }
    return -1;
}

static void speedtest_log_signal(lisa_modem_t *modem, const char *phase)
{
    int csq;
    int ber;
    int dbm;

    if (!lisa_modem_get_signal_quality_on(modem, &csq, &ber)) {
        LISA_LOGW(LOG_TAG, "%s signal query failed", phase);
        return;
    }
    if (csq == 99 || csq < 0) {
        LISA_LOGI(LOG_TAG, "%s signal: csq=%d rssi=unknown ber=%d",
                  phase, csq, ber);
        return;
    }

    if (csq == 0) {
        dbm = -113;
    } else if (csq >= 31) {
        dbm = -51;
    } else {
        dbm = -113 + (2 * csq);
    }
    LISA_LOGI(LOG_TAG, "%s signal: csq=%d rssi=%d dBm ber=%d",
              phase, csq, dbm, ber);
}

static void speedtest_log_result(const char *name, uint32_t bytes,
                                 uint32_t elapsed_ms)
{
    uint32_t kib_s_x100;
    uint32_t mbps_x100;
    uint32_t total_mib_x100;

    if (elapsed_ms == 0U) {
        elapsed_ms = 1U;
    }
    kib_s_x100 = (uint32_t)(((uint64_t)bytes * 1000ULL * 100ULL) /
                             elapsed_ms / 1024ULL);
    mbps_x100 = (uint32_t)(((uint64_t)bytes * 8ULL * 1000ULL * 100ULL) /
                            elapsed_ms / 1000000ULL);
    total_mib_x100 = (uint32_t)(((uint64_t)bytes * 100ULL) /
                                1024ULL / 1024ULL);

    LISA_LOGI(LOG_TAG, "%s result:", name);
    LISA_LOGI(LOG_TAG, "  total size: %u bytes (%u.%02u MiB)",
              bytes, total_mib_x100 / 100U, total_mib_x100 % 100U);
    LISA_LOGI(LOG_TAG, "  total time: %u ms (%u.%03u s)",
              elapsed_ms, elapsed_ms / 1000U, elapsed_ms % 1000U);
    LISA_LOGI(LOG_TAG, "  average speed: %u.%02u KiB/s (%u.%02u Mbps)",
              kib_s_x100 / 100U, kib_s_x100 % 100U,
              mbps_x100 / 100U, mbps_x100 % 100U);
}

static void speedtest_log_progress(const char *name, uint32_t total_body,
                                   uint32_t now_ms, uint32_t *window_ms,
                                   uint32_t *window_body)
{
    uint32_t elapsed_ms = now_ms - *window_ms;
    uint32_t delta;
    uint32_t kib_s_x100;

    if (elapsed_ms < SPEEDTEST_PROGRESS_LOG_INTERVAL_MS) {
        return;
    }
    delta = total_body - *window_body;
    kib_s_x100 = (uint32_t)(((uint64_t)delta * 1000ULL * 100ULL) /
                            elapsed_ms / 1024ULL);
    LISA_LOGI(LOG_TAG, "%s progress: total=%u bytes interval=%u.%02u KiB/s",
              name, total_body, kib_s_x100 / 100U, kib_s_x100 % 100U);
    *window_ms = now_ms;
    *window_body = total_body;
}

static bool speedtest_count_body(size_t received, int content_length,
                                 uint32_t *total_body, uint32_t *start_ms)
{
    size_t count = received;

    if (count == 0U) {
        return false;
    }
    if (*start_ms == 0U) {
        *start_ms = speedtest_now_ms();
    }
    if (content_length >= 0 &&
        *total_body + count > (uint32_t)content_length) {
        count = (uint32_t)content_length - *total_body;
    }
    *total_body += (uint32_t)count;
    return content_length >= 0 && *total_body >= (uint32_t)content_length;
}

static int speedtest_pull_one(lisa_modem_t *modem,
                              const speedtest_target_t *target)
{
    speedtest_url_info_t url;
    struct sockaddr_in address;
    struct timeval send_timeout = {
        .tv_sec = SPEEDTEST_SEND_TIMEOUT_MS / 1000U,
        .tv_usec = (SPEEDTEST_SEND_TIMEOUT_MS % 1000U) * 1000U,
    };
    struct timeval recv_timeout = {
        .tv_sec = SPEEDTEST_RECV_TIMEOUT_MS / 1000U,
        .tv_usec = (SPEEDTEST_RECV_TIMEOUT_MS % 1000U) * 1000U,
    };
    uint8_t *recv_buf = NULL;
    char header_buf[SPEEDTEST_HEADER_BUF_SIZE];
    char request[1024];
    char host_header[160];
    char ip_text[16] = {0};
    size_t header_len = 0U;
    uint32_t total_body = 0U;
    uint32_t body_start_ms = 0U;
    uint32_t window_ms;
    uint32_t window_body = 0U;
    int socket_fd = -1;
    int content_length = -1;
    int http_status = -1;
    int ret = -1;
    bool header_done = false;

    if (target == NULL || !speedtest_parse_url(target->url, &url)) {
        LISA_LOGE(LOG_TAG, "invalid speed test URL");
        return -1;
    }

    recv_buf = pvPortMalloc(SPEEDTEST_RECV_BUF_SIZE);
    if (recv_buf == NULL) {
        LISA_LOGE(LOG_TAG, "allocate %u-byte receive buffer failed",
                  SPEEDTEST_RECV_BUF_SIZE);
        return -1;
    }

    LISA_LOGI(LOG_TAG, "start %s over USB ECM: %s", target->name, target->url);
    speedtest_log_signal(modem, "before");

    if (!speedtest_resolve_addr(&url, &address)) {
        goto cleanup;
    }
    (void)inet_ntop(AF_INET, &address.sin_addr, ip_text, sizeof(ip_text));
    LISA_LOGI(LOG_TAG, "target resolved: host=%s ip=%s port=%u",
              url.host, ip_text, url.port);

    socket_fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_fd < 0) {
        LISA_LOGE(LOG_TAG, "socket create failed: errno=%d", errno);
        goto cleanup;
    }
    (void)lwip_setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO,
                          &send_timeout, sizeof(send_timeout));
    (void)lwip_setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO,
                          &recv_timeout, sizeof(recv_timeout));

    if (lwip_connect(socket_fd, (const struct sockaddr *)&address,
                     sizeof(address)) != 0) {
        LISA_LOGE(LOG_TAG, "connect failed: errno=%d", errno);
        goto cleanup;
    }

    if (url.port == 80U) {
        (void)snprintf(host_header, sizeof(host_header), "%s", url.host);
    } else {
        (void)snprintf(host_header, sizeof(host_header), "%s:%u",
                       url.host, url.port);
    }
    ret = snprintf(request, sizeof(request),
                   "GET %s HTTP/1.1\r\n"
                   "Host: %s\r\n"
                   "User-Agent: arcs-4g-usb-ecm-speedtest/1.0\r\n"
                   "Accept: */*\r\n"
                   "Connection: close\r\n"
                   "\r\n",
                   url.path, host_header);
    if (ret <= 0 || ret >= (int)sizeof(request) ||
        speedtest_send_all(socket_fd, request, (size_t)ret) != 0) {
        LISA_LOGE(LOG_TAG, "send HTTP request failed: errno=%d", errno);
        ret = -1;
        goto cleanup;
    }

    memset(header_buf, 0, sizeof(header_buf));
    window_ms = speedtest_now_ms();
    while (1) {
        int recv_len = lwip_recv(socket_fd, recv_buf,
                                 SPEEDTEST_RECV_BUF_SIZE, 0);
        uint32_t now_ms = speedtest_now_ms();

        if (recv_len < 0) {
            LISA_LOGE(LOG_TAG, "recv failed: errno=%d total=%u",
                      errno, total_body);
            ret = -1;
            break;
        }
        if (recv_len == 0) {
            ret = 0;
            break;
        }

        if (!header_done) {
            size_t old_header_len = header_len;
            size_t copy_len = (size_t)recv_len;
            char *header_end;

            if (copy_len > sizeof(header_buf) - 1U - header_len) {
                copy_len = sizeof(header_buf) - 1U - header_len;
            }
            memcpy(header_buf + header_len, recv_buf, copy_len);
            header_len += copy_len;
            header_buf[header_len] = '\0';
            header_end = strstr(header_buf, "\r\n\r\n");
            if (header_end == NULL) {
                if (copy_len < (size_t)recv_len ||
                    header_len >= sizeof(header_buf) - 1U) {
                    LISA_LOGE(LOG_TAG, "HTTP header is too large");
                    ret = -1;
                    break;
                }
                continue;
            }

            header_done = true;
            http_status = speedtest_parse_http_status(header_buf);
            content_length = speedtest_parse_content_length(header_buf);
            LISA_LOGI(LOG_TAG, "HTTP status=%d content_length=%d",
                      http_status, content_length);
            if (http_status != 200) {
                ret = -1;
                break;
            }

            {
                size_t header_total = (size_t)(header_end - header_buf) + 4U;
                size_t current_header = header_total > old_header_len
                                            ? header_total - old_header_len
                                            : 0U;

                if (current_header > (size_t)recv_len) {
                    LISA_LOGE(LOG_TAG, "invalid HTTP header offset");
                    ret = -1;
                    break;
                }
                if (speedtest_count_body((size_t)recv_len - current_header,
                                         content_length, &total_body,
                                         &body_start_ms)) {
                    ret = 0;
                    break;
                }
            }
        } else if (speedtest_count_body((size_t)recv_len, content_length,
                                        &total_body, &body_start_ms)) {
            ret = 0;
            break;
        }

        speedtest_log_progress(target->name, total_body, now_ms,
                               &window_ms, &window_body);
    }

    if (ret != 0 || !header_done || total_body == 0U || body_start_ms == 0U) {
        LISA_LOGE(LOG_TAG, "%s did not receive a complete HTTP body", target->name);
        ret = -1;
        goto cleanup;
    }
    if (content_length >= 0 && total_body != (uint32_t)content_length) {
        LISA_LOGE(LOG_TAG, "size mismatch: received=%u expected=%d",
                  total_body, content_length);
        ret = -1;
        goto cleanup;
    }

    speedtest_log_result(target->name, total_body,
                         speedtest_now_ms() - body_start_ms);
    ret = 0;

cleanup:
    if (socket_fd >= 0) {
        (void)lwip_close(socket_fd);
    }
    speedtest_log_signal(modem, "after");
    vPortFree(recv_buf);
    return ret;
}

int main(int argc, char **argv)
{
    static const speedtest_target_t target = {
        .name = "customer",
        .url = SPEEDTEST_URL_CUSTOMER,
    };
    lisa_modem_t *modem;

    (void)argc;
    (void)argv;

    LISA_LOGI(LOG_TAG, "NT26 USB ECM 4G HTTP downlink speed test");
    if (!speedtest_lwip_init()) {
        goto exit;
    }

    modem = modem_usb_ecm_open();
    if (modem == NULL) {
        LISA_LOGE(LOG_TAG, "bring up NT26 USB ECM network failed");
        goto exit;
    }

    (void)speedtest_pull_one(modem, &target);
    modem_usb_ecm_close(modem);
    LISA_LOGI(LOG_TAG, "speed test complete");

exit:
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000U));
    }
    return 0;
}
