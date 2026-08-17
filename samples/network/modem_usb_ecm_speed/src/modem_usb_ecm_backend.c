/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "4g.ecm.backend"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "ClockManager.h"
#include "Driver_GPIO.h"
#include "IOMuxManager.h"
#include "arcs_ap.h"

#include "FreeRTOS.h"
#include "task.h"

#include "lwip/dhcp.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"

#include "sys_init.h"
#include "usbh_core.h"
#include "usbh_serial.h"

#include "modem_usb_ecm_backend.h"
#include "transport/at_transport_usbh_serial.h"

const modem_driver_ops_t *lierda_nt26_endpoint_get_ops(void);

#define NT26_USB_VID                     0x3505
#define NT26_USB_PID_ECM                 0x0003
#define NT26_USB_AT_INTF_NUM             3
#define NT26_USB_AT_MAX_TTYS             4
#define NT26_USB_AT_SCAN_DELAY_MS        500U
#define NT26_USB_AT_POLL_INTERVAL_MS     20U
#define NT26_USB_AT_CMD_TIMEOUT_MS       3000U
#define NT26_USB_BOOT_DELAY_MS           3000U
#define NT26_USB_SIM_TIMEOUT_MS          60000U
#define NT26_USB_REG_TIMEOUT_MS          120000U
#define NT26_USB_LINK_TIMEOUT_MS         15000U
#define NT26_USB_DHCP_TIMEOUT_MS         120000U
#define NT26_USB_STATE_POLL_MS           500U
#define NT26_USB_HOST_BUSID              0
#define NT26_USB_HOST_BASE               0x41000000UL
#define NT26_POWER_ON_PIN_NUM            6
#define NT26_SLEEP_PIN_NUM               2
#define NT26_CONTROL_PIN_MASK            (CSK_GPIO_PIN6 | CSK_GPIO_PIN2)

extern struct netif g_cdc_ecm_netif;

static bool s_usb_host_initialized;

static const char *usb_event_name(uint8_t event)
{
    switch (event) {
    case USBH_EVENT_ERROR:
        return "ERROR";
    case USBH_EVENT_DEVICE_RESET:
        return "DEVICE_RESET";
    case USBH_EVENT_DEVICE_CONNECTED:
        return "DEVICE_CONNECTED";
    case USBH_EVENT_DEVICE_DISCONNECTED:
        return "DEVICE_DISCONNECTED";
    case USBH_EVENT_DEVICE_CONFIGURED:
        return "DEVICE_CONFIGURED";
    case USBH_EVENT_INTERFACE_UNSUPPORTED:
        return "INTERFACE_UNSUPPORTED";
    case USBH_EVENT_INTERFACE_START:
        return "INTERFACE_START";
    case USBH_EVENT_INTERFACE_STOP:
        return "INTERFACE_STOP";
    case USBH_EVENT_INIT:
        return "INIT";
    case USBH_EVENT_DEINIT:
        return "DEINIT";
    default:
        return "OTHER";
    }
}

static void usbh_event_handler(uint8_t busid, uint8_t hub_index, uint8_t hub_port,
                               uint8_t intf, uint8_t event)
{
    LISA_LOGI(LOG_TAG, "USB bus=%u hub=%u port=%u intf=%u event=%u (%s)",
              busid, hub_index, hub_port, intf, event, usb_event_name(event));
}

static bool modem_nt26_power_on(void)
{
    void *gpiob = GPIOB();
    int ret;

    if (gpiob == NULL) {
        LISA_LOGE(LOG_TAG, "GPIOB unavailable for NT26 power control");
        return false;
    }

    ret = GPIO_Initialize(gpiob, NULL, NULL);
    if (ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "GPIOB initialize failed: %d", ret);
        return false;
    }

    ret = IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B,
                                    NT26_POWER_ON_PIN_NUM,
                                    CSK_IOMUX_FUNC_DEFAULT);
    if (ret == CSK_DRIVER_OK) {
        ret = IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B,
                                        NT26_SLEEP_PIN_NUM,
                                        CSK_IOMUX_FUNC_DEFAULT);
    }
    if (ret == CSK_DRIVER_OK) {
        ret = GPIO_PinWrite(gpiob, NT26_CONTROL_PIN_MASK, 0U);
    }
    if (ret == CSK_DRIVER_OK) {
        ret = GPIO_SetDir(gpiob, NT26_CONTROL_PIN_MASK, CSK_GPIO_DIR_OUTPUT);
    }
    if (ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "NT26 power GPIO configuration failed: %d", ret);
        (void)GPIO_Uninitialize(gpiob);
        return false;
    }

    LISA_LOGI(LOG_TAG, "NT26 control ready: PB6=low (RESET_N released), PB2=low");
    return true;
}

static bool modem_usb_host_ensure_initialized(void)
{
    if (s_usb_host_initialized) {
        return true;
    }

    LISA_LOGI(LOG_TAG, "Initializing USB host for NT26 ECM");
    if (usbh_initialize(NT26_USB_HOST_BUSID, NT26_USB_HOST_BASE,
                        usbh_event_handler) != 0) {
        LISA_LOGE(LOG_TAG, "USB host initialization failed");
        return false;
    }
    s_usb_host_initialized = true;
    return true;
}

static bool modem_usb_matches_nt26_at(const struct usbh_serial *serial)
{
    if (serial == NULL || serial->hport == NULL) {
        return false;
    }

    return serial->hport->device_desc.idVendor == NT26_USB_VID &&
           serial->hport->device_desc.idProduct == NT26_USB_PID_ECM &&
           serial->intf == NT26_USB_AT_INTF_NUM;
}

static lisa_modem_t *modem_usb_try_open_control(void)
{
    char devname[16];

    for (int i = 0; i < NT26_USB_AT_MAX_TTYS; ++i) {
        struct usbh_serial *serial;
        at_transport_t *transport;
        at_transport_usbh_serial_config_t cfg =
            AT_TRANSPORT_USBH_SERIAL_CONFIG_DEFAULT();
        lisa_modem_t *modem;

        (void)snprintf(devname, sizeof(devname), "/dev/ttyUSB%d", i);
        serial = usbh_serial_open(devname,
                                  USBH_SERIAL_O_RDWR | USBH_SERIAL_O_NONBLOCK);
        if (serial == NULL) {
            continue;
        }
        if (!modem_usb_matches_nt26_at(serial)) {
            usbh_serial_close(serial);
            continue;
        }

        cfg.baudrate = 115200U;
        cfg.rx_timeout_ms = NT26_USB_AT_POLL_INTERVAL_MS;
        transport = at_transport_usbh_serial_create(serial, true, &cfg);
        if (transport == NULL) {
            usbh_serial_close(serial);
            continue;
        }

        modem = lisa_modem_create_with_transport_and_control(
            transport, true, lierda_nt26_endpoint_get_ops());
        if (modem != NULL) {
            LISA_LOGI(LOG_TAG, "Using NT26 USB AT interface %u via %s",
                      serial->intf, devname);
            return modem;
        }
    }

    return NULL;
}

static lisa_modem_t *modem_usb_open_control_wait(void)
{
    bool announced = false;

    while (1) {
        lisa_modem_t *modem = modem_usb_try_open_control();

        if (modem != NULL) {
            return modem;
        }
        if (!announced) {
            LISA_LOGI(LOG_TAG, "Waiting for NT26 USB AT interface (intf=%u)",
                      NT26_USB_AT_INTF_NUM);
            announced = true;
        }
        vTaskDelay(pdMS_TO_TICKS(NT26_USB_AT_SCAN_DELAY_MS));
    }
}

static bool modem_usb_query_qcfg(at_client_t *client, const char *key, int *value)
{
    char command[32];
    char response[128] = {0};
    const char *line;

    if (client == NULL || key == NULL || value == NULL) {
        return false;
    }

    (void)snprintf(command, sizeof(command), "AT+QCFG=\"%s\"", key);
    if (!at_client_exec_text_cmd(client, command, response, sizeof(response),
                                 NT26_USB_AT_CMD_TIMEOUT_MS)) {
        LISA_LOGE(LOG_TAG, "AT query failed: %s", command);
        return false;
    }

    line = strstr(response, "+QCFG:");
    if (line == NULL || sscanf(line, "+QCFG: \"%*[^\"]\",%d", value) != 1) {
        LISA_LOGE(LOG_TAG, "Cannot parse %s response: %s", command, response);
        return false;
    }
    LISA_LOGI(LOG_TAG, "%s=%d", key, *value);
    return true;
}

static int modem_usb_configure_ecm(lisa_modem_t *modem)
{
    at_client_t *client = lisa_modem_get_client(modem);
    int usbnet = -1;
    int nat = -1;
    bool changed = false;

    if (!modem_usb_query_qcfg(client, "usbnet", &usbnet) ||
        !modem_usb_query_qcfg(client, "nat", &nat)) {
        return -1;
    }

    if (usbnet != 1) {
        if (!at_client_send_cmd(client, "AT+QCFG=\"usbnet\",1",
                                NT26_USB_AT_CMD_TIMEOUT_MS, true)) {
            return -1;
        }
        changed = true;
    }
    if (nat != 1) {
        if (!at_client_send_cmd(client, "AT+QCFG=\"nat\",1",
                                NT26_USB_AT_CMD_TIMEOUT_MS, true)) {
            return -1;
        }
        changed = true;
    }

    if (!changed) {
        return 0;
    }
    if (!at_client_send_cmd(client, "AT+CFUN=1,1",
                            NT26_USB_AT_CMD_TIMEOUT_MS, true)) {
        return -1;
    }

    LISA_LOGI(LOG_TAG, "NT26 USB mode updated, waiting for module reboot");
    return 1;
}

static bool modem_usb_wait_sim_ready(lisa_modem_t *modem)
{
    uint32_t waited_ms = 0U;

    while (waited_ms < NT26_USB_SIM_TIMEOUT_MS) {
        modem_control_sim_result_t result = {0};

        if (lisa_modem_query_sim_on(modem, &result) &&
            result.state == MODEM_CONTROL_SIM_READY) {
            LISA_LOGI(LOG_TAG, "NT26 SIM is ready");
            return true;
        }
        if (result.state == MODEM_CONTROL_SIM_NOT_INSERTED) {
            LISA_LOGE(LOG_TAG, "NT26 SIM is not inserted");
            return false;
        }
        if (result.state == MODEM_CONTROL_SIM_PIN_REQUIRED) {
            LISA_LOGE(LOG_TAG, "NT26 SIM requires PIN/PUK");
            return false;
        }

        vTaskDelay(pdMS_TO_TICKS(NT26_USB_STATE_POLL_MS));
        waited_ms += NT26_USB_STATE_POLL_MS;
    }

    LISA_LOGE(LOG_TAG, "Timed out waiting for NT26 SIM");
    return false;
}

static bool modem_usb_wait_registration(lisa_modem_t *modem)
{
    uint32_t waited_ms = 0U;
    bool announced = false;

    while (waited_ms < NT26_USB_REG_TIMEOUT_MS) {
        modem_control_registration_result_t result = {0};

        if (lisa_modem_query_registration_on(modem, &result) &&
            (result.state == MODEM_CONTROL_REG_REGISTERED_HOME ||
             result.state == MODEM_CONTROL_REG_REGISTERED_ROAMING)) {
            LISA_LOGI(LOG_TAG, "NT26 registered on cellular network (stat=%d)",
                      result.raw_stat);
            return true;
        }
        if (!announced) {
            LISA_LOGI(LOG_TAG, "Waiting for NT26 cellular registration");
            announced = true;
        }

        vTaskDelay(pdMS_TO_TICKS(1000U));
        waited_ms += 1000U;
    }

    LISA_LOGE(LOG_TAG, "Timed out waiting for NT26 cellular registration");
    return false;
}

static bool modem_usb_query_network(at_client_t *client, bool *active)
{
    char response[128] = {0};
    const char *line;
    int type;
    int cid;
    int urc_enabled;
    int state;

    if (client == NULL || active == NULL ||
        !at_client_exec_text_cmd(client, "AT+QNETDEVCTL?", response,
                                 sizeof(response), NT26_USB_AT_CMD_TIMEOUT_MS)) {
        return false;
    }

    line = strstr(response, "+QNETDEVCTL:");
    if (line == NULL ||
        sscanf(line, "+QNETDEVCTL: %d,%d,%d,%d",
               &type, &cid, &urc_enabled, &state) != 4) {
        LISA_LOGE(LOG_TAG, "Cannot parse QNETDEVCTL response: %s", response);
        return false;
    }

    *active = type == 3 && cid == 1 && urc_enabled == 1 && state == 1;
    LISA_LOGI(LOG_TAG, "QNETDEVCTL type=%d cid=%d urc=%d state=%d",
              type, cid, urc_enabled, state);
    return true;
}

static bool modem_usb_start_network(lisa_modem_t *modem)
{
    at_client_t *client = lisa_modem_get_client(modem);
    uint32_t waited_ms = 0U;
    bool active = false;

    if (modem_usb_query_network(client, &active) && active) {
        return true;
    }
    if (!at_client_send_cmd(client, "AT+QNETDEVCTL=3,1,1",
                            NT26_USB_AT_CMD_TIMEOUT_MS, true)) {
        LISA_LOGE(LOG_TAG, "Failed to start NT26 ECM network");
        return false;
    }

    while (waited_ms < NT26_USB_LINK_TIMEOUT_MS) {
        if (modem_usb_query_network(client, &active) && active) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(1000U));
        waited_ms += 1000U;
    }

    LISA_LOGE(LOG_TAG, "Timed out starting NT26 ECM network");
    return false;
}

static bool modem_usb_wait_ecm_ready(void)
{
    uint32_t waited_ms = 0U;
    bool announced = false;

    while (waited_ms < NT26_USB_DHCP_TIMEOUT_MS) {
        struct netif *netif = &g_cdc_ecm_netif;

        if (netif_is_up(netif) && netif_is_link_up(netif) &&
            dhcp_supplied_address(netif)) {
            char ip[16] = {0};
            char gateway[16] = {0};

            LOCK_TCPIP_CORE();
            netif_set_default(netif);
            (void)ipaddr_ntoa_r(netif_ip_addr4(netif), ip, sizeof(ip));
            (void)ipaddr_ntoa_r(netif_ip_gw4(netif), gateway, sizeof(gateway));
            UNLOCK_TCPIP_CORE();
            LISA_LOGI(LOG_TAG, "NT26 ECM ready: IPv4=%s gateway=%s",
                      ip, gateway);
            return true;
        }
        if (!announced) {
            LISA_LOGI(LOG_TAG, "Waiting for NT26 ECM interface and DHCP lease");
            announced = true;
        }

        vTaskDelay(pdMS_TO_TICKS(NT26_USB_STATE_POLL_MS));
        waited_ms += NT26_USB_STATE_POLL_MS;
    }

    LISA_LOGE(LOG_TAG, "Timed out waiting for NT26 ECM DHCP lease");
    return false;
}

lisa_modem_t *modem_usb_ecm_open(void)
{
    lisa_modem_t *modem = NULL;
    bool rebooted = false;

    if (!modem_nt26_power_on() || !modem_usb_host_ensure_initialized()) {
        return NULL;
    }

    while (1) {
        int configure_result;

        modem = modem_usb_open_control_wait();
        configure_result = modem_usb_configure_ecm(modem);
        if (configure_result < 0) {
            LISA_LOGE(LOG_TAG, "Failed to configure NT26 USB ECM mode");
            goto fail;
        }
        if (configure_result == 0) {
            break;
        }
        if (rebooted) {
            LISA_LOGE(LOG_TAG, "NT26 still requests ECM reconfiguration after reboot");
            goto fail;
        }

        rebooted = true;
        lisa_modem_destroy(modem);
        modem = NULL;
        vTaskDelay(pdMS_TO_TICKS(NT26_USB_BOOT_DELAY_MS));
    }

    if (!modem_usb_wait_sim_ready(modem) ||
        !modem_usb_wait_registration(modem) ||
        !modem_usb_start_network(modem) ||
        !modem_usb_wait_ecm_ready()) {
        goto fail;
    }

    return modem;

fail:
    lisa_modem_destroy(modem);
    return NULL;
}

void modem_usb_ecm_close(lisa_modem_t *modem)
{
    lisa_modem_destroy(modem);
}

static int usb_host_hw_init(void)
{
    IP_CMN_SYS->REG_USB_CTRL1.bit.USBPHY_OUTCLKSEL = 0x1;
    IP_SYSCTRL->REG_PERI_CLK_CFG6.bit.ENA_USB_CLK = 0x1;
    IP_CMN_SYS->REG_USB_CTRL1.bit.USBC_CFG_IDDIG = 0x0;
    IP_CMN_SYS->REG_USB_CTRL1.bit.UTMI_DATABUS16_8 = 0x1;
    return 0;
}

SYS_INIT(usb_host_hw_init, SYS_INIT_LEVEL_PRE_DEVICES_INIT, 0);
