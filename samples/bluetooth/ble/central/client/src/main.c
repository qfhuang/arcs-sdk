/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "ble_test"
#include <lisa_log.h>

#include "ble_test_client.h"

#include "FreeRTOS.h"
#include "arcs_ap_base.h"
#include "flash_if.h"
#include "lisa_bluetooth.h"
#include "lisa_shell.h"
#include "nvs.h"
#include "spiflash.h"
#include "task.h"

#if CFG_NVS
#define NVDS_FLASH_ADDRESS_OFFSET 0xFF8000U
#define NVDS_FLASH_SIZE 0x8000U

static struct nvs_fs arcs_nvs_fs;
static FLASH_DEV arcs_flash_dev = {
    .base_addr = CMN_FLASHC_BASE,
    .d_width = 4,
    .sclk_div = 0xff,
    .run_mod = RUN_WITHOUT_INT,
    .timeout = 0x180000,
};

static int arcs_nvs_init(void)
{
    struct flash_pages_info info;
    int ret;

    ret = flash_if_init(&arcs_flash_dev, 0, 0);
    if (ret != 0) {
        return ret;
    }

    arcs_nvs_fs.offset = NVDS_FLASH_ADDRESS_OFFSET;
    arcs_nvs_fs.flash_device = &arcs_flash_dev;
    ret = flash_get_page_info_by_offs(&arcs_flash_dev, arcs_nvs_fs.offset,
                                      &info);
    if (ret != 0) {
        return ret;
    }
    arcs_nvs_fs.sector_size = info.size;
    arcs_nvs_fs.sector_count = NVDS_FLASH_SIZE / info.size;
    return nvds_init(&arcs_nvs_fs);
}
#else
static int arcs_nvs_init(void)
{
    return 0;
}
#endif

int main(int argc, char **argv)
{
    int ret;

    (void)argc;
    (void)argv;
    LOGI("BLE central test client starting");

    ret = arcs_nvs_init();
    if (ret != 0) {
        LOGE("NVS init failed: %d", ret);
        return ret;
    }
    ret = ble_test_client_app_init();
    if (ret != 0) {
        LOGE("test client init failed: %d", ret);
        return ret;
    }
    ret = lisa_shell_init();
    if (ret != 0) {
        LOGE("Shell init failed: %d", ret);
        return ret;
    }
    ret = lisa_bluetooth_init(ble_test_client_on_stack_ready);
    if (ret != 0) {
        LOGE("Bluetooth init failed: %d", ret);
        return ret;
    }
    ret = lisa_bluetooth_open();
    if (ret != 0) {
        LOGE("Bluetooth open failed: %d", ret);
        return ret;
    }

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
