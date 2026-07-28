/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief LISA PM WiFi keep-alive MQTT 订阅示例（CP 核）
 */

#define LOG_TAG "lisa_pm_mqtt_cp"
#include <lisa_log.h>

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "FreeRTOS.h"
#include "task.h"

#include "core_mqtt.h"
#include "lisa_pm.h"
#include "lisa_wifi.h"
#include "ls_event.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "mac_manager.h"
#include "mac_manager_ops.h"
#include "net_al.h"
#include "net_def.h"
#include "net_ip.h"
#include "wifi_api.h"

#define TARGET_WIFI_SSID    "YOUR_WIFI_SSID"
#define TARGET_WIFI_PWD     "YOUR_WIFI_PASSWORD"

#define MQTT_BROKER_HOST            "broker.emqx.io"
#define MQTT_BROKER_PORT            1883
#define MQTT_CLIENT_ID              "arcs_pm_keep_alive_sub"
#define MQTT_TOPIC_SUB              "arcs/pm/keep_alive"

#define WIFI_PS_LISTEN_INTERVAL     10
#define WIFI_WAIT_TIMEOUT_S         30
#define MQTT_NETWORK_BUFFER_SIZE    1024
#define MQTT_PROCESS_LOOP_DELAY_MS  1000

#ifndef EXPECTED_CP_FLASH_BASE
#define EXPECTED_CP_FLASH_BASE      0x30100000U
#endif

#ifndef EXPECTED_CP_PSRAM_BASE
#define EXPECTED_CP_PSRAM_BASE      0x28400000U
#endif

#ifndef EXPECTED_CP_PSRAM_SIZE
#define EXPECTED_CP_PSRAM_SIZE      0x00400000U
#endif

_Static_assert(CONFIG_MEM_FLASH_BASE == EXPECTED_CP_FLASH_BASE,
               "CP flash base must match top-level CMake/remote memap");
_Static_assert(CONFIG_MEM_PSRAM_BASE == EXPECTED_CP_PSRAM_BASE,
               "CP PSRAM base must be 0x28400000");
_Static_assert(CONFIG_MEM_PSRAM_SIZE == EXPECTED_CP_PSRAM_SIZE,
               "CP PSRAM size must be 4M");

struct NetworkContext {
    int socket;
};

static mac_manager_t *g_mac_manager;
static volatile bool g_wifi_connected;
static volatile bool g_ip_ready;
static bool g_low_power_enabled;
static uint8_t g_mqtt_buffer[MQTT_NETWORK_BUFFER_SIZE];

static const char *wakeup_cause_str(lisa_pm_wakeup_cause_t cause)
{
    switch (cause) {
    case LISA_PM_WAKEUP_TIMER:   return "TIMER";
    case LISA_PM_WAKEUP_RTC:     return "RTC";
    case LISA_PM_WAKEUP_BT:      return "BT";
    case LISA_PM_WAKEUP_WIFI:    return "WIFI";
    case LISA_PM_WAKEUP_GPIO:    return "GPIO";
    default:                     return "UNKNOWN";
    }
}

static void cp_after_wake(void *user_data, lisa_pm_wakeup_cause_t cause)
{
    (void)user_data;
    LOGI("CP after_wake cause=%s", wakeup_cause_str(cause));
}

static const lisa_pm_sleep_callback_t g_cp_sleep_callback = {
    .before_sleep = NULL,
    .after_wake = cp_after_wake,
    .user_data = NULL,
};

static int enable_auto_light_sleep(void)
{
    if (g_low_power_enabled) {
        return 0;
    }

    if (lisa_pm_wifi_set_ps_mode(LISA_PM_WIFI_PS_LISTEN) != 0) {
        LOGE("enable WiFi LISTEN power save failed");
        return -1;
    }

    if (net_enable_keep_alive() != 0) {
        LOGE("net_enable_keep_alive failed");
        return -1;
    }

    if (lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP) != 0) {
        LOGE("set AUTO_LIGHT_SLEEP failed");
        return -1;
    }

    g_low_power_enabled = true;
    LOGI("AUTO_LIGHT_SLEEP enabled, WiFi keep-alive on");
    return 0;
}

static int8_t custom_get_wifi_mac(uint8_t mac[6])
{
    int8_t ret;

    if ((mac == NULL) || (g_mac_manager == NULL)) {
        return -1;
    }

    ret = mac_manager_get(g_mac_manager, mac, 6);
    LOGI("custom MAC ret=%d %02X:%02X:%02X:%02X:%02X:%02X",
         ret, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return ret;
}

static void dhcp_status_callback(int vif, bool success, uint32_t ip,
                                 uint32_t mask, uint32_t gw, void *arg)
{
    (void)mask;
    (void)gw;
    (void)arg;

    if (success) {
        g_ip_ready = true;
        LOGI("DHCP success on VIF-%d: %d.%d.%d.%d",
             vif,
             ip & 0xff,
             (ip >> 8) & 0xff,
             (ip >> 16) & 0xff,
             (ip >> 24) & 0xff);
    }
}

static int app_wifi_event_handler(void *arg, event_module_t mod, int id, void *data)
{
    net_if_t *nif;

    (void)arg;
    (void)mod;
    (void)data;

    switch (id) {
    case EVENT_WIFI_CONNECTED:
        g_wifi_connected = true;
        LOGI("WiFi connected");
        nif = net_if_get(WIFI_VIF_STA_IDX);
        net_if_up(nif);
        if (!nif->static_ip) {
            ls_dhcpc_start(WIFI_VIF_STA_IDX);
        } else {
            g_ip_ready = true;
        }
        break;

    case EVENT_WIFI_DISCONNECT:
    case EVENT_WIFI_STA_CONNECT_FAIL:
        g_wifi_connected = false;
        g_ip_ready = false;
        LOGI("WiFi disconnected or connect failed: event=%d", id);
        break;

    default:
        break;
    }

    return 0;
}

static void connect_target_ap(void)
{
    wifi_connect_cfg_t conn = {0};

    strncpy((char *)conn.ssid, TARGET_WIFI_SSID, sizeof(conn.ssid) - 1);
    strncpy((char *)conn.key, TARGET_WIFI_PWD, sizeof(conn.key) - 1);
    conn.dhcp_mode = DHCP_CLIENT;
    conn.sec = WIFI_SEC_AUTO;

    wifi_sta_connect(&conn);
    LOGI("WiFi connecting to %s", TARGET_WIFI_SSID);
}

static void cb_lisa_wifi_init_done(void)
{
    LOGI("lisa_wifi init done");
    ls_event_register_cb(EVENT_WIFI, EVENT_ID_ALL, app_wifi_event_handler, NULL);
    wifi_sta_mode_enable();
    wifi_sta_auto_reconnect_enable();

    lisa_pm_wifi_set_listen_interval(WIFI_PS_LISTEN_INTERVAL);
    connect_target_ap();
}

static int wait_for_wifi_ready(void)
{
    int timeout = WIFI_WAIT_TIMEOUT_S;

    while (timeout > 0) {
        if (g_wifi_connected && g_ip_ready) {
            return 0;
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
        timeout--;
    }

    LOGE("WiFi/IP wait timeout");
    return -1;
}

static int32_t transport_recv(NetworkContext_t *ctx, void *buffer, size_t bytes)
{
    int ret = recv(ctx->socket, buffer, bytes, 0);

    if (ret < 0) {
        return (errno == EWOULDBLOCK || errno == EAGAIN) ? 0 : -1;
    }

    return ret;
}

static int32_t transport_send(NetworkContext_t *ctx, const void *buffer, size_t bytes)
{
    int ret = send(ctx->socket, buffer, bytes, 0);

    if (ret < 0) {
        return (errno == EWOULDBLOCK || errno == EAGAIN) ? 0 : -1;
    }

    return ret;
}

static uint32_t get_time_ms(void)
{
    return xTaskGetTickCount() * portTICK_PERIOD_MS;
}

static void mqtt_event_callback(MQTTContext_t *ctx, MQTTPacketInfo_t *packet,
                                MQTTDeserializedInfo_t *info)
{
    (void)ctx;

    if (packet->type == MQTT_PACKET_TYPE_SUBACK) {
        LOGI("MQTT subscribed: %s", MQTT_TOPIC_SUB);
    } else if (packet->type == MQTT_PACKET_TYPE_PUBLISH) {
        MQTTPublishInfo_t *publish = info->pPublishInfo;
        LOGI("MQTT message topic=%.*s payload=%.*s",
             (int)publish->topicNameLength, publish->pTopicName,
             (int)publish->payloadLength, (char *)publish->pPayload);
    }
}

static int connect_to_broker(struct NetworkContext *ctx)
{
    struct sockaddr_in addr;
    struct hostent *host;
    int flags;

    ctx->socket = socket(AF_INET, SOCK_STREAM, 0);
    if (ctx->socket < 0) {
        return -1;
    }

    host = gethostbyname(MQTT_BROKER_HOST);
    if (host == NULL) {
        close(ctx->socket);
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(MQTT_BROKER_PORT);
    memcpy(&addr.sin_addr, host->h_addr, host->h_length);

    if (connect(ctx->socket, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(ctx->socket);
        return -1;
    }

    flags = fcntl(ctx->socket, F_GETFL, 0);
    fcntl(ctx->socket, F_SETFL, flags | O_NONBLOCK);

    LOGI("Connected to MQTT broker %s:%d", MQTT_BROKER_HOST, MQTT_BROKER_PORT);
    return 0;
}

static int mqtt_subscribe_loop(void)
{
    MQTTContext_t mqtt;
    MQTTConnectInfo_t connect_info = {0};
    MQTTSubscribeInfo_t sub_info = {0};
    MQTTFixedBuffer_t network_buffer = {
        .pBuffer = g_mqtt_buffer,
        .size = sizeof(g_mqtt_buffer),
    };
    struct NetworkContext network = {0};
    TransportInterface_t transport = {
        .recv = transport_recv,
        .send = transport_send,
        .pNetworkContext = &network,
    };
    MQTTStatus_t status;
    bool session_present = false;

    if (connect_to_broker(&network) != 0) {
        LOGE("connect MQTT broker failed");
        return -1;
    }

    status = MQTT_Init(&mqtt, &transport, get_time_ms,
                       mqtt_event_callback, &network_buffer);
    if (status != MQTTSuccess) {
        LOGE("MQTT_Init failed: %s", MQTT_Status_strerror(status));
        return -1;
    }

    connect_info.cleanSession = true;
    connect_info.pClientIdentifier = MQTT_CLIENT_ID;
    connect_info.clientIdentifierLength = strlen(MQTT_CLIENT_ID);
    connect_info.keepAliveSeconds = 60;

    status = MQTT_Connect(&mqtt, &connect_info, NULL, 5000, &session_present);
    if (status != MQTTSuccess) {
        LOGE("MQTT_Connect failed: %s", MQTT_Status_strerror(status));
        return -1;
    }

    sub_info.qos = MQTTQoS0;
    sub_info.pTopicFilter = MQTT_TOPIC_SUB;
    sub_info.topicFilterLength = strlen(MQTT_TOPIC_SUB);

    status = MQTT_Subscribe(&mqtt, &sub_info, 1, MQTT_GetPacketId(&mqtt));
    if (status != MQTTSuccess) {
        LOGE("MQTT_Subscribe failed: %s", MQTT_Status_strerror(status));
        return -1;
    }

    MQTT_ProcessLoop(&mqtt);
    enable_auto_light_sleep();

    while (1) {
        status = MQTT_ProcessLoop(&mqtt);
        if (status != MQTTSuccess && status != MQTTNeedMoreBytes) {
            LOGE("MQTT_ProcessLoop: %s", MQTT_Status_strerror(status));
        }
        vTaskDelay(pdMS_TO_TICKS(MQTT_PROCESS_LOOP_DELAY_MS));
    }

    return 0;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    LOGI("=== LISA PM WiFi keep-alive MQTT CP ===");

    if (lisa_pm_init() != 0) {
        LOGE("lisa_pm_init failed");
        return -1;
    }

    lisa_pm_sleep_callback_register(&g_cp_sleep_callback);

    mac_manager_config_t mcfg = {
        .random_mac_if_mac_invalid = false,
    };
    g_mac_manager = mac_manager_init(mac_manager_ops_get()->mem_ops,
                                     mac_manager_ops_get()->content_ops,
                                     &mcfg);
    if (g_mac_manager == NULL) {
        LOGE("mac_manager_init failed");
        return -1;
    }

    net_dhcp_register_status_callback(dhcp_status_callback, NULL);

    lisa_wifi_ops_t ops = {
        .init_done = cb_lisa_wifi_init_done,
        .custom_mac = custom_get_wifi_mac,
    };
    if (lisa_wifi_init(&ops) != 0) {
        LOGE("lisa_wifi_init failed");
        return -1;
    }

    if (wait_for_wifi_ready() != 0) {
        return -1;
    }

    return mqtt_subscribe_loop();
}
