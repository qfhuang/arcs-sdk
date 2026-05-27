/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief wifi_ps + MQTT 示例
 *
 * 在 basic 子工程的 WiFi 自动轻睡眠基础上挂一个 MQTT 客户端：
 *   - 连上 broker、订阅 MQTT_TOPIC_SUB
 *   - 启动时往 MQTT_TOPIC_PUB 发一条 "hello"
 *   - 收到下行消息时打印
 *   - MQTT_ProcessLoop 前后用 lisa_pm_wifi_lock_acquire/release 包裹，
 *     避免在 socket 收发中途进 light sleep 导致丢包
 *
 * 使用前修改 main.c 顶部的 SSID/密码、broker host/port。
 * 配合 ../mqtt_test.sh 可在 Linux 主机上启动 Mosquitto 并与设备互发消息。
 */

#define LOG_TAG "wifi_ps_mqtt"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>

#include "FreeRTOS.h"
#include "task.h"
#include "IOMuxManager.h"

#include "lisa_pm.h"

#include "mac_manager.h"
#include "mac_manager_ops.h"
#include "lisa_wifi.h"
#include "wifi_api.h"
#include "net_al.h"
#include "net_def.h"
#include "ls_event.h"
#include "core_mqtt.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"

/* ============================================================
 * 使用前请按实际环境修改
 * ============================================================ */
#define TARGET_WIFI_SSID            "YOUR_WIFI_SSID"
#define TARGET_WIFI_PWD             "YOUR_WIFI_PASSWORD"

#define MQTT_BROKER_HOST            "192.168.32.191"
#define MQTT_BROKER_PORT            1883
#define MQTT_CLIENT_ID              "arcs_mqtt_client"
#define MQTT_TOPIC_PUB              "arcs/test/pub"
#define MQTT_TOPIC_SUB              "arcs/test/sub"
#define MQTT_KEEPALIVE_S            120

#define WIFI_PS_LISTEN_INTERVAL     10
#define NETWORK_BUFFER_SIZE         1024

static mac_manager_t *m_mac_manager;
static volatile bool g_ip_ready = false;

struct NetworkContext {
    int socket;
};

static struct NetworkContext g_net_ctx     = { .socket = -1 };
static uint8_t                g_net_buf[NETWORK_BUFFER_SIZE];
static MQTTContext_t          g_mqtt;
static TransportInterface_t   g_transport;
static MQTTFixedBuffer_t      g_net_buf_desc;

void lisa_uart1_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 4, CSK_IOMUX_FUNC_ALTER3);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 5, CSK_IOMUX_FUNC_ALTER3);
}

/* ============================================================
 * WiFi 起来 → 进 AUTO_LIGHT_SLEEP（与 basic 一致）
 * ============================================================ */

static int8_t custom_get_wifi_mac(uint8_t mac[6])
{
    return mac_manager_get(m_mac_manager, mac, 6);
}

static void dhcp_status_callback(int vif, bool success, uint32_t ip,
                                  uint32_t mask, uint32_t gw, void *arg)
{
    (void)vif; (void)mask; (void)gw; (void)arg;
    if (success) {
        LOGI("DHCP success: %d.%d.%d.%d",
             ip & 0xff, (ip >> 8) & 0xff, (ip >> 16) & 0xff, (ip >> 24) & 0xff);
        g_ip_ready = true;
    } else {
        g_ip_ready = false;
    }
}

static int app_wifi_event_handler(void *arg, event_module_t mod, int id, void *data)
{
    (void)arg; (void)mod; (void)data;
    net_if_t *nif;
    switch (id) {
    case EVENT_WIFI_CONNECTED:
        LOGI("WiFi connected");
        nif = net_if_get(WIFI_VIF_STA_IDX);
        net_if_up(nif);
        if (!nif->static_ip) ls_dhcpc_start(WIFI_VIF_STA_IDX);
        else g_ip_ready = true;
        break;
    case EVENT_WIFI_DISCONNECT:
    case EVENT_WIFI_STA_CONNECT_FAIL:
        LOGI("WiFi disconnected (event=%d)", id);
        g_ip_ready = false;
        ls_dhcpc_stop(WIFI_VIF_STA_IDX);
        net_if_down(net_if_get(WIFI_VIF_STA_IDX));
        break;
    default:
        break;
    }
    return 0;
}

static void cb_lisa_wifi_init_done(void)
{
    ls_event_register_cb(EVENT_WIFI, EVENT_ID_ALL, app_wifi_event_handler, NULL);
    wifi_sta_mode_enable();
    wifi_sta_auto_reconnect_enable();

    lisa_pm_wifi_ps_config_t cfg = { .listen_interval = WIFI_PS_LISTEN_INTERVAL };
    lisa_pm_wifi_set_ps_mode(LISA_PM_WIFI_PS_LISTEN, &cfg);

    wifi_connect_cfg_t conn = {0};
    strncpy((char *)conn.ssid, TARGET_WIFI_SSID, WIFI_SSID_LEN);
    strncpy((char *)conn.key,  TARGET_WIFI_PWD,  WIFI_PASSWORD_LEN);
    conn.dhcp_mode = DHCP_CLIENT;
    conn.sec = WIFI_SEC_AUTO;
    wifi_sta_connect(&conn);
}

/* ============================================================
 * MQTT 客户端
 * ============================================================ */

static int32_t transport_recv(NetworkContext_t *ctx, void *buf, size_t n)
{
    int ret = recv(ctx->socket, buf, n, 0);
    if (ret < 0) {
        return (errno == EWOULDBLOCK || errno == EAGAIN) ? 0 : -1;
    }
    return ret;
}

static int32_t transport_send(NetworkContext_t *ctx, const void *buf, size_t n)
{
    int ret = send(ctx->socket, buf, n, 0);
    if (ret < 0) {
        return (errno == EWOULDBLOCK || errno == EAGAIN) ? 0 : -1;
    }
    return ret;
}

static uint32_t get_time_ms(void)
{
    return xTaskGetTickCount() * portTICK_PERIOD_MS;
}

static void mqtt_event_callback(MQTTContext_t *ctx, MQTTPacketInfo_t *pkt,
                                 MQTTDeserializedInfo_t *deser)
{
    (void)ctx;
    if (pkt->type == MQTT_PACKET_TYPE_PUBLISH) {
        MQTTPublishInfo_t *pub = deser->pPublishInfo;
        if (pub) {
            LOGI("RX: topic=%.*s, payload=%.*s",
                 (int)pub->topicNameLength, pub->pTopicName,
                 (int)pub->payloadLength,  (char *)pub->pPayload);
        }
    } else if (pkt->type == MQTT_PACKET_TYPE_SUBACK) {
        LOGI("SUBACK");
    } else if (pkt->type == MQTT_PACKET_TYPE_PUBACK) {
        LOGI("PUBACK");
    }
}

static int mqtt_socket_connect(void)
{
    g_net_ctx.socket = socket(AF_INET, SOCK_STREAM, 0);
    if (g_net_ctx.socket < 0) {
        LOGE("socket() failed");
        return -1;
    }

    struct hostent *h = gethostbyname(MQTT_BROKER_HOST);
    if (!h) {
        LOGE("resolve %s failed", MQTT_BROKER_HOST);
        close(g_net_ctx.socket);
        return -1;
    }

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(MQTT_BROKER_PORT);
    memcpy(&addr.sin_addr, h->h_addr, h->h_length);

    if (connect(g_net_ctx.socket, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        LOGE("connect %s:%d failed", MQTT_BROKER_HOST, MQTT_BROKER_PORT);
        close(g_net_ctx.socket);
        return -1;
    }

    int flags = fcntl(g_net_ctx.socket, F_GETFL, 0);
    fcntl(g_net_ctx.socket, F_SETFL, flags | O_NONBLOCK);

    LOGI("Connected to MQTT broker %s:%d", MQTT_BROKER_HOST, MQTT_BROKER_PORT);
    return 0;
}

static int mqtt_start(void)
{
    if (mqtt_socket_connect() != 0) {
        return -1;
    }

    g_transport.recv = transport_recv;
    g_transport.send = transport_send;
    g_transport.pNetworkContext = &g_net_ctx;

    g_net_buf_desc.pBuffer = g_net_buf;
    g_net_buf_desc.size    = NETWORK_BUFFER_SIZE;

    if (MQTT_Init(&g_mqtt, &g_transport, get_time_ms, mqtt_event_callback,
                  &g_net_buf_desc) != MQTTSuccess) {
        LOGE("MQTT_Init failed");
        return -1;
    }

    MQTTConnectInfo_t conn = {
        .cleanSession           = true,
        .pClientIdentifier      = MQTT_CLIENT_ID,
        .clientIdentifierLength = strlen(MQTT_CLIENT_ID),
        .keepAliveSeconds       = MQTT_KEEPALIVE_S,
    };
    bool session_present;
    if (MQTT_Connect(&g_mqtt, &conn, NULL, 5000, &session_present) != MQTTSuccess) {
        LOGE("MQTT_Connect failed");
        return -1;
    }
    LOGI("MQTT connected");

    MQTTSubscribeInfo_t sub = {
        .qos              = MQTTQoS0,
        .pTopicFilter     = MQTT_TOPIC_SUB,
        .topicFilterLength= strlen(MQTT_TOPIC_SUB),
    };
    if (MQTT_Subscribe(&g_mqtt, &sub, 1, MQTT_GetPacketId(&g_mqtt)) != MQTTSuccess) {
        LOGE("MQTT_Subscribe failed");
        return -1;
    }

    const char *hello = "hello from arcs";
    MQTTPublishInfo_t pub = {
        .qos              = MQTTQoS0,
        .pTopicName       = MQTT_TOPIC_PUB,
        .topicNameLength  = strlen(MQTT_TOPIC_PUB),
        .pPayload         = hello,
        .payloadLength    = strlen(hello),
    };
    if (MQTT_Publish(&g_mqtt, &pub, MQTT_GetPacketId(&g_mqtt)) != MQTTSuccess) {
        LOGE("MQTT_Publish failed");
        return -1;
    }
    LOGI("Published: %s", hello);
    return 0;
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;

    LOGI("=== lisa_pm wifi_ps + MQTT ===");

    if (lisa_pm_init() != 0) {
        LOGE("lisa_pm_init failed");
        return -1;
    }

    mac_manager_config_t mcfg = { .random_mac_if_mac_invalid = false };
    m_mac_manager = mac_manager_init(mac_manager_ops_get()->mem_ops,
                                     mac_manager_ops_get()->content_ops, &mcfg);
    net_dhcp_register_status_callback(dhcp_status_callback, NULL);

    lisa_wifi_ops_t ops = {
        .init_done  = cb_lisa_wifi_init_done,
        .custom_mac = custom_get_wifi_mac,
    };
    lisa_wifi_init(&ops);

    LOGI("Waiting for WiFi + IP...");
    while (!g_ip_ready) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    if (mqtt_start() != 0) {
        return -1;
    }

    net_enable_keep_alive();
    if (lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP) != 0) {
        LOGE("set AUTO_LIGHT_SLEEP failed");
        return -1;
    }
    LOGI("AUTO_LIGHT_SLEEP enabled");

    /* 主循环：周期处理 MQTT。lisa_pm_wifi_lock_acquire/release 保护收发临界段，
     * 避免 MQTT_ProcessLoop 中途被 light sleep 切断 */
    while (1) {
        lisa_pm_wifi_lock_acquire();
        MQTTStatus_t st = MQTT_ProcessLoop(&g_mqtt);
        lisa_pm_wifi_lock_release();

        if (st != MQTTSuccess && st != MQTTNeedMoreBytes) {
            LOGE("MQTT_ProcessLoop status=%d", st);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    return 0;
}
