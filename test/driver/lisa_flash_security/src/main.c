#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lisa_device.h"
#include "lisa_flash.h"

#define FLASH_DEVICE "flash0"
#define SECURITY_SIZE 0x100U

static uint8_t backup[SECURITY_SIZE];
static uint8_t readback[SECURITY_SIZE];
static uint8_t pattern[SECURITY_SIZE];

static int restore_security(lisa_device_t *flash)
{
    if (lisa_flash_security_erase(flash, 0) != LISA_DEVICE_OK ||
        lisa_flash_security_write(flash, 0, backup, sizeof(backup)) != LISA_DEVICE_OK ||
        lisa_flash_security_read(flash, 0, readback, sizeof(readback)) != LISA_DEVICE_OK) {
        return -1;
    }

    return memcmp(backup, readback, sizeof(backup)) == 0 ? 0 : -1;
}

int main(void)
{
    lisa_device_t *flash = lisa_device_get(FLASH_DEVICE);
    int ret;

    if (!flash) {
        printf("FLASH SECURITY FAIL: device not found\n");
        return 1;
    }

    if (lisa_flash_security_read(flash, 0, NULL, 1) != LISA_DEVICE_ERR_INVALID ||
        lisa_flash_security_read(flash, 0, readback, 0) != LISA_DEVICE_ERR_INVALID ||
        lisa_flash_security_read(flash, SECURITY_SIZE, readback, 1) != LISA_DEVICE_ERR_INVALID ||
        lisa_flash_security_write(flash, SECURITY_SIZE - 1, readback, 2) != LISA_DEVICE_ERR_INVALID ||
        lisa_flash_security_erase(flash, 1) != LISA_DEVICE_ERR_INVALID) {
        printf("FLASH SECURITY FAIL: parameter validation\n");
        return 1;
    }

    ret = lisa_flash_security_read(flash, 0, backup, sizeof(backup));
    if (ret == LISA_DEVICE_ERR_NOT_SUPPORT) {
        printf("FLASH SECURITY UNSUPPORTED PASS\n");
        return 0;
    }
    if (ret != LISA_DEVICE_OK) {
        printf("FLASH SECURITY FAIL: backup read %d\n", ret);
        return 1;
    }

    for (size_t i = 0; i < sizeof(pattern); ++i) {
        pattern[i] = (uint8_t)(0xA5U ^ i);
    }

    ret = lisa_flash_security_erase(flash, 0);
    if (ret == LISA_DEVICE_OK) {
        memset(readback, 0, sizeof(readback));
        ret = lisa_flash_security_read(flash, 0, readback, sizeof(readback));
    }
    if (ret == LISA_DEVICE_OK) {
        for (size_t i = 0; i < sizeof(readback); ++i) {
            if (readback[i] != 0xFFU) {
                ret = LISA_DEVICE_ERR_IO;
                break;
            }
        }
    }
    if (ret == LISA_DEVICE_OK) {
        ret = lisa_flash_security_write(flash, 1, pattern + 1, SECURITY_SIZE - 1);
    }
    if (ret == LISA_DEVICE_OK) {
        ret = lisa_flash_security_read(flash, 1, readback + 1, SECURITY_SIZE - 1);
    }
    if (ret == LISA_DEVICE_OK &&
        memcmp(pattern + 1, readback + 1, SECURITY_SIZE - 1) != 0) {
        ret = LISA_DEVICE_ERR_IO;
    }

    if (restore_security(flash) != 0) {
        printf("FLASH SECURITY FAIL: restore\n");
        return 1;
    }
    if (ret != LISA_DEVICE_OK) {
        printf("FLASH SECURITY FAIL: read/write/erase %d\n", ret);
        return 1;
    }

    printf("FLASH SECURITY SUPPORTED PASS\n");
    return 0;
}
