#define TAG "boot.ota.lc"
#include "boot_ota_lifecycle.h"

#include <stddef.h>

#include "boot_control_store.h"
#include "boot_ota_request.h"
#include "lisa_log.h"

static int boot_ota_lifecycle_clear_request_and_restore_normal(const uboot_ota_request_t *request)
{
    if (request == NULL) {
        LOGE("clear_request: request is NULL");
        return BOOT_OTA_LIFECYCLE_FAILED;
    }

    if (boot_ota_request_clear() != 0) {
        LOGE("clear_request: boot_ota_request_clear failed");
        boot_ota_request_set_mode(BOOT_MODE_UPDATE);
        return BOOT_OTA_LIFECYCLE_FAILED;
    }

    if (boot_ota_request_set_mode(BOOT_MODE_NORMAL) == 0) {
        return 0;
    }

    LOGE("clear_request: set BOOT_MODE_NORMAL failed, restoring UPDATE mode");
    boot_ota_request_save(request);
    boot_ota_request_set_mode(BOOT_MODE_UPDATE);
    return BOOT_OTA_LIFECYCLE_FAILED;
}

int boot_ota_lifecycle_run(boot_ota_lifecycle_handler_t handler, void *ctx)
{
    int handler_result;
    uboot_ota_request_t request;
    uboot_ota_failure_info_t failure;

    if (boot_ota_request_get_mode() != BOOT_MODE_UPDATE) {
        return BOOT_OTA_LIFECYCLE_IDLE;
    }

    if (handler == NULL) {
        LOGE("handler is NULL");
        boot_ota_request_set_mode(BOOT_MODE_UPDATE);
        return BOOT_OTA_LIFECYCLE_FAILED;
    }

    if (boot_ota_request_load(&request) != 0) {
        LOGE("boot_ota_request_load failed");
        boot_ota_request_set_mode(BOOT_MODE_UPDATE);
        return BOOT_OTA_LIFECYCLE_FAILED;
    }

    failure.source = request.source;
    failure.reason = UBOOT_OTA_FAILURE_INTERNAL;
    failure.detail = UBOOT_OTA_FAILURE_DETAIL_UNKNOWN;

    handler_result = handler(&request, &failure, ctx);
    if (handler_result == 0) {
        if (boot_ota_lifecycle_clear_request_and_restore_normal(&request) != 0) {
            LOGE("clear_request_and_restore_normal failed after update success");
            return BOOT_OTA_LIFECYCLE_FAILED;
        }
        if (boot_control_store_clear_failure() != 0) {
            LOGE("boot_control_store_clear_failure failed");
            return BOOT_OTA_LIFECYCLE_FAILED;
        }
        return BOOT_OTA_LIFECYCLE_UPDATED;
    }

    if (boot_control_store_set_failure(&failure) != 0) {
        LOGE("boot_control_store_set_failure failed");
        boot_ota_request_set_mode(BOOT_MODE_UPDATE);
        return BOOT_OTA_LIFECYCLE_FAILED;
    }

    if (handler_result == BOOT_OTA_LIFECYCLE_FAILED_DISCARD_REQUEST) {
        if (boot_ota_lifecycle_clear_request_and_restore_normal(&request) != 0) {
            LOGE("clear_request_and_restore_normal failed on discard");
            return BOOT_OTA_LIFECYCLE_FAILED;
        }
        return BOOT_OTA_LIFECYCLE_DISCARDED;
    }

    LOGE("handler failed, result=%d", handler_result);
    boot_ota_request_set_mode(BOOT_MODE_UPDATE);
    return BOOT_OTA_LIFECYCLE_FAILED;
}
