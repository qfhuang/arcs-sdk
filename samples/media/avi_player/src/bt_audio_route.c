/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bt_audio_route.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "bt_audio_interface_virtual.h"
#include "bt_audio_types.h"
#include "lisa_bluetooth.h"
#include "lisa_kv.h"
#include "lisa_shell.h"
#include "shell.h"

#ifdef LOG_TAG
#undef LOG_TAG
#endif
#define LOG_TAG "bt_audio_route"
#include <lisa_log.h>

/* The current public header declares vintf_init(), while the implementation
 * and upstream sample expose bt_vintf_init(). Keep this local until the header
 * is fixed in the shared component.
 */
bt_audio_error_t bt_vintf_init(void);
bt_audio_error_t bt_vintf_set_encode_mode(bool encode_pcm);

#define BT_ROUTE_OPEN_TIMEOUT_MS 5000U

typedef struct {
    bool initialized;
    bool a2dp_connected;
    bool stream_open;
    uint8_t a2dp_conidx;
    SemaphoreHandle_t open_sem;
    TaskHandle_t close_task;
    volatile bool force_close_stack;
    bt_audio_format_t bt_format;
} bt_audio_route_ctx_t;

static bt_audio_route_ctx_t s_bt_route;

static void bt_audio_route_close_task(void *arg)
{
    (void)arg;

    vTaskDelay(pdMS_TO_TICKS(200));

    bool force_close = s_bt_route.force_close_stack;
    s_bt_route.force_close_stack = false;

    if (force_close) {
        bt_audio_route_close_stack();
    } else if (s_bt_route.initialized && !s_bt_route.a2dp_connected &&
               !s_bt_route.stream_open && lisa_bluetooth_is_opened()) {
        int ret = lisa_bluetooth_close();
        LISA_LOGI(LOG_TAG, "auto bt_close after A2DP disconnect ret=%d opened=%d",
                  ret, lisa_bluetooth_is_opened());
    }

    s_bt_route.close_task = NULL;
    vTaskDelete(NULL);
}

static void bt_audio_route_schedule_close(void)
{
    if (s_bt_route.close_task) {
        return;
    }

    if (xTaskCreate(bt_audio_route_close_task, "bt_close", 2048, NULL,
                    tskIDLE_PRIORITY + 1, &s_bt_route.close_task) != pdPASS) {
        s_bt_route.close_task = NULL;
        LISA_LOGW(LOG_TAG, "failed to create bt_close task");
    }
}

static void bt_audio_route_open_complete(bt_audio_format_t format)
{
    s_bt_route.bt_format = format;
    s_bt_route.stream_open = true;
    if (s_bt_route.open_sem) {
        xSemaphoreGive(s_bt_route.open_sem);
    }
}

static void bt_audio_route_profile_cb(uint8_t conidx, int profile, bool connected)
{
    if (profile != LISA_BT_PROFILE_A2DP) {
        return;
    }

    s_bt_route.a2dp_connected = connected;
    s_bt_route.a2dp_conidx = connected ? conidx : 0xff;
    if (!connected && s_bt_route.stream_open) {
        s_bt_route.stream_open = false;
    }
    if (!connected) {
        bt_audio_route_schedule_close();
    }

    LISA_LOGI(LOG_TAG, "A2DP %s: conidx=%u",
              connected ? "connected" : "disconnected", conidx);
}

static void bt_audio_route_discovery_cb(const lisa_bt_discovery_info_t *info)
{
    if (!info) {
        return;
    }

    LISA_LOGI(LOG_TAG, "BT device[%02X:%02X:%02X:%02X:%02X:%02X] RSSI=%d Name=%.*s",
              info->addr.addr[0], info->addr.addr[1], info->addr.addr[2],
              info->addr.addr[3], info->addr.addr[4], info->addr.addr[5],
              info->rssi, info->name_len, info->name);
}

void bt_audio_route_init(void)
{
    int ret;

    if (s_bt_route.initialized) {
        return;
    }

    memset(&s_bt_route, 0, sizeof(s_bt_route));
    s_bt_route.a2dp_conidx = 0xff;
    s_bt_route.open_sem = xSemaphoreCreateBinary();
    if (!s_bt_route.open_sem) {
        LISA_LOGE(LOG_TAG, "Failed to create open semaphore");
        return;
    }

    lisa_kv_init();
    lisa_bluetooth_init(NULL);
    lisa_bluetooth_register_discovery_callback(bt_audio_route_discovery_cb);
    lisa_bt_classic_register_profile_cb(bt_audio_route_profile_cb);

    ret = bt_vintf_init();
    if (ret != BT_AUDIO_OK && ret != BT_AUDIO_ERR_INVALID_STATE) {
        LISA_LOGE(LOG_TAG, "bt_vintf_init failed: %d", ret);
        return;
    }

    s_bt_route.initialized = true;
    LISA_LOGI(LOG_TAG, "Bluetooth audio route initialized");
}

static int bt_audio_route_ensure_initialized(void)
{
    if (!s_bt_route.initialized) {
        bt_audio_route_init();
    }

    return s_bt_route.initialized ? 0 : -EIO;
}

static int bt_audio_route_open_stack_wait(uint32_t timeout_ms)
{
    int ret = bt_audio_route_ensure_initialized();
    if (ret != 0) {
        return ret;
    }

    ret = lisa_bluetooth_open();
    if (ret != 0) {
        return ret;
    }

    uint32_t waited_ms = 0;
    while (!lisa_bluetooth_is_opened() && waited_ms < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(50));
        waited_ms += 50U;
    }

    return lisa_bluetooth_is_opened() ? 0 : -ETIMEDOUT;
}

bool bt_audio_route_is_ready(void)
{
    return s_bt_route.initialized && lisa_bluetooth_is_opened() && s_bt_route.a2dp_connected;
}

int bt_audio_route_open(uint32_t timeout_ms)
{
    bt_audio_error_t err;
    vintf_open_info_t info;

    if (!bt_audio_route_is_ready()) {
        return -ENODEV;
    }

    if (s_bt_route.stream_open) {
        return 0;
    }

    while (xSemaphoreTake(s_bt_route.open_sem, 0) == pdTRUE) {
    }

    err = bt_vintf_set_encode_mode(true);
    if (err != BT_AUDIO_OK) {
        LISA_LOGE(LOG_TAG, "bt_vintf_set_encode_mode failed: %d", err);
        return -EIO;
    }

    memset(&info, 0, sizeof(info));
    info.type = VINTF_PROFILE_PLAYBACK;
    info.open_complete_callback = bt_audio_route_open_complete;

    err = vintf_profile_open(&info);
    if (err != BT_AUDIO_OK) {
        LISA_LOGE(LOG_TAG, "vintf_profile_open failed: %d", err);
        return -EIO;
    }

    if (timeout_ms == 0U) {
        timeout_ms = BT_ROUTE_OPEN_TIMEOUT_MS;
    }

    if (xSemaphoreTake(s_bt_route.open_sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        LISA_LOGE(LOG_TAG, "Timed out opening A2DP stream");
        (void)vintf_profile_abort_open(1000);
        return -ETIMEDOUT;
    }

    LISA_LOGI(LOG_TAG, "A2DP stream open: %u Hz, %u ch, %u bits",
              (unsigned)s_bt_route.bt_format.sample_rate,
              (unsigned)s_bt_route.bt_format.channels,
              (unsigned)s_bt_route.bt_format.bits_per_sample);
    return 0;
}

void bt_audio_route_close(void)
{
    if (!s_bt_route.stream_open) {
        return;
    }

    (void)vintf_playback_drain(1000);
    (void)vintf_profile_close_with_timeout(2000);
    s_bt_route.stream_open = false;
}

void bt_audio_route_close_fast(void)
{
    if (!s_bt_route.stream_open) {
        return;
    }

    /* Route recovery must not drain queued A2DP audio: draining races with the
     * speaker renderer and can stop the DAC after speaker playback has started.
     */
    (void)vintf_profile_close_with_timeout(300);
    s_bt_route.stream_open = false;
}

void bt_audio_route_close_stack(void)
{
    bt_audio_route_close();
    s_bt_route.a2dp_connected = false;
    s_bt_route.a2dp_conidx = 0xff;
    s_bt_route.force_close_stack = false;

    if (lisa_bluetooth_is_opened()) {
        int ret = lisa_bluetooth_close();
        LISA_LOGI(LOG_TAG, "bt stack close ret=%d opened=%d",
                  ret, lisa_bluetooth_is_opened());
    }
}

void bt_audio_route_request_close_stack(void)
{
    s_bt_route.force_close_stack = true;
    bt_audio_route_schedule_close();
}

bool bt_audio_route_get_format(bt_audio_format_t *format)
{
    if (!format || !s_bt_route.stream_open) {
        return false;
    }

    *format = s_bt_route.bt_format;
    return format->sample_rate != 0U &&
           format->channels != 0U &&
           format->bits_per_sample == 16U;
}

static int bt_audio_route_write_pcm_s16le(av_render_t *render,
                                          const uint8_t *pcm,
                                          uint32_t size,
                                          uint32_t pts_ms,
                                          void *user)
{
    (void)render;
    (void)pts_ms;
    (void)user;

    if (!pcm || size == 0U || !s_bt_route.stream_open) {
        return -EINVAL;
    }

    int ret = vintf_playback_write(pcm, size);
    if (ret < 0) {
        LISA_LOGE(LOG_TAG, "vintf_playback_write failed: %d", ret);
        s_bt_route.stream_open = false;
        return ret;
    }

    return 0;
}

static void bt_audio_route_stop(av_render_t *render, void *user)
{
    (void)render;
    (void)user;
    bt_audio_route_close();
}

static const av_render_audio_renderer_ops_t s_bt_audio_renderer_ops = {
    .write_pcm_s16le = bt_audio_route_write_pcm_s16le,
    .stop = bt_audio_route_stop,
};

const av_render_audio_renderer_ops_t *bt_audio_route_renderer_ops(void)
{
    return &s_bt_audio_renderer_ops;
}

static int cmd_bt_open(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    int ret = bt_audio_route_open_stack_wait(3000);
    LISA_LOGI(LOG_TAG, "bt_open ret=%d opened=%d", ret, lisa_bluetooth_is_opened());
    return ret;
}

static int cmd_bt_close(int argc, char *argv[])
{
    int ret;

    (void)argc;
    (void)argv;

    if (!s_bt_route.initialized) {
        LISA_LOGI(LOG_TAG, "bt_close ret=0 opened=0");
        return 0;
    }

    bt_audio_route_close_stack();

    uint32_t waited_ms = 0;
    while (lisa_bluetooth_is_opened() && waited_ms < 3000U) {
        vTaskDelay(pdMS_TO_TICKS(50));
        waited_ms += 50U;
    }

    ret = lisa_bluetooth_is_opened() ? -EIO : 0;
    LISA_LOGI(LOG_TAG, "bt_close ret=%d opened=%d", ret, lisa_bluetooth_is_opened());
    return ret;
}

static int cmd_bt_inquiry(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    int ret = bt_audio_route_open_stack_wait(3000);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "bt_inquiry open failed: %d", ret);
        return ret;
    }

    return lisa_bluetooth_inquiry_start(GAPM_DISC_TYPE_GEN_DISC, MAX_DISCOVERED_DEVICES);
}

static int cmd_bt_connect(int argc, char *argv[])
{
    if (argc < 2) {
        LISA_LOGE(LOG_TAG, "Usage: bt_connect <device_name>");
        return -EINVAL;
    }

    int ret = bt_audio_route_open_stack_wait(3000);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "bt_connect open failed: %d", ret);
        return ret;
    }

    return lisa_bluetooth_connect_by_name(argv[1]);
}

static int cmd_bt_connect_index(int argc, char *argv[])
{
    if (argc < 2) {
        LISA_LOGE(LOG_TAG, "Usage: bt_connect_index <device_index>");
        return -EINVAL;
    }

    int ret = bt_audio_route_open_stack_wait(3000);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "bt_connect_index open failed: %d", ret);
        return ret;
    }

    return lisa_bluetooth_connect_by_index((uint8_t)atoi(argv[1]));
}

static int parse_bt_addr(const char *str, gap_bdaddr_t *addr)
{
    char *end = NULL;

    if (!str || !addr) {
        return -EINVAL;
    }

    memset(addr, 0, sizeof(*addr));
    for (int i = 0; i < 6; i++) {
        unsigned long value = strtoul(str, &end, 16);
        if (end == str || value > 0xff) {
            return -EINVAL;
        }
        addr->addr[i] = (uint8_t)value;
        if (i < 5) {
            if (*end != ':') {
                return -EINVAL;
            }
            str = end + 1;
        } else if (*end != '\0') {
            return -EINVAL;
        }
    }

    return 0;
}

static int cmd_bt_connect_addr(int argc, char *argv[])
{
    gap_bdaddr_t addr;

    if (argc < 2 || parse_bt_addr(argv[1], &addr) != 0) {
        LISA_LOGE(LOG_TAG, "Usage: bt_connect_addr <XX:XX:XX:XX:XX:XX>");
        return -EINVAL;
    }

    int ret = bt_audio_route_open_stack_wait(3000);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "bt_connect_addr open failed: %d", ret);
        return ret;
    }

    return lisa_bluetooth_connect_by_addr(&addr);
}

static int cmd_bt_audio_volume(int argc, char *argv[])
{
    if (argc < 2) {
        LISA_LOGE(LOG_TAG, "Usage: bt_audio_volume <0-100>");
        return -EINVAL;
    }

    int volume = atoi(argv[1]);
    if (volume < 0 || volume > 100) {
        LISA_LOGE(LOG_TAG, "Volume must be 0-100");
        return -EINVAL;
    }

    bt_audio_error_t err = vintf_set_volume((uint8_t)volume);
    if (err != BT_AUDIO_OK) {
        LISA_LOGE(LOG_TAG, "vintf_set_volume failed: %d", err);
        return -EIO;
    }
    return 0;
}

static int cmd_bt_status(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    LISA_LOGI(LOG_TAG, "initialized=%d opened=%d a2dp_connected=%d stream_open=%d conidx=%u",
              s_bt_route.initialized,
              lisa_bluetooth_is_opened(),
              s_bt_route.a2dp_connected,
              s_bt_route.stream_open,
              s_bt_route.a2dp_conidx);
    return 0;
}

SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN),
                 bt_open, cmd_bt_open, open bluetooth stack);
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN),
                 bt_close, cmd_bt_close, close bluetooth stack);
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN),
                 bt_inquiry, cmd_bt_inquiry, scan bluetooth devices);
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN),
                 bt_connect, cmd_bt_connect, connect bluetooth device by name);
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN),
                 bt_connect_index, cmd_bt_connect_index, connect bluetooth device by index);
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN),
                 bt_connect_addr, cmd_bt_connect_addr, connect bluetooth device by address);
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN),
                 bt_audio_volume, cmd_bt_audio_volume, set bluetooth audio volume);
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN),
                 bt_status, cmd_bt_status, show bluetooth audio status);
