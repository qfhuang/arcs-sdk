/*
 * Hardware-accelerated SHA-256 backed by the on-chip HSU block.
 *
 * Ported from solutions/boot/src/sha256/sha256.c. Two adaptations vs. the
 * upstream copy:
 *   1. The callback typedef is `sha256_done_cb_t` (per uboot's sha256.h),
 *      not `sha256_update_callback_t`.
 *   2. `sha256_update` takes `const void *data` to match the uboot header.
 *
 * Sync mode (cb == NULL): caller-thread polls REG_STATUS_SET.DONE_SET_SHA.
 * Async mode (cb != NULL): a dedicated FreeRTOS task drains a 2-deep queue,
 * an HSU IRQ wakes the task via a binary semaphore, and the callback returns
 * the consumed buffer to the caller for re-use (true I/O / hash overlap).
 */

#include "Driver_CRYPTO.h"
#include "sysheap.h"
#include "crypto_hsu_reg.h"
#include "arcs_ap.h"
#include "cache.h"

#include <stdint.h>
#include <string.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"
#include "sha256.h"

#define SHA256_BUFF_SIZE         64
#define SHA256_CALC_ONCE_MAX_LEN (CRYPTO_MAX_PACKAGE_SIZE)

static int sha256_update_sync(void *ctx, const uint8_t *data, uint32_t len);

struct sha256_ctx {
    CRYPTO_HSU_RegDef *hw;
    uint8_t *buff;
    uint8_t buff_len;
    uint8_t first;
    uint8_t last;
    TaskHandle_t task;
    QueueHandle_t queue;
    SemaphoreHandle_t sem;
    sha256_done_cb_t cb;
    void *user_data;
    uint8_t *curr_data;
    uint32_t curr_len;
    volatile uint8_t idle;
    volatile uint8_t async;
};

struct queue_data {
    uint8_t *data;
    uint32_t len;
};

static void sha256_task(void *p)
{
    struct sha256_ctx *ctx = p;
    while (1) {
        struct queue_data data = {0};
        if (xQueueReceive(ctx->queue, &data, portMAX_DELAY) == pdTRUE) {
            ctx->idle = 0;
            ctx->curr_data = data.data;
            ctx->curr_len = data.len;
            sha256_update_sync(ctx, data.data, data.len);
            ctx->cb(ctx, data.data, data.len, ctx->user_data);
            ctx->idle = 1;
        }
    }

    vTaskDelete(NULL);
}

void *sha256_init(sha256_done_cb_t cb, void *user_data)
{
    struct sha256_ctx *ctx = inram_malloc(4, sizeof(struct sha256_ctx));
    if (ctx == NULL) {
        printf("sha256 init failed: context allocation failed\n");
        return NULL;
    }

    memset(ctx, 0, sizeof(struct sha256_ctx));

    ctx->hw = ((CRYPTO_HSU_RegDef *)HSU_BASE);
    if (ctx->hw == NULL) {
        printf("sha256 init failed: invalid hardware base address\n");
        goto out;
    }

    ctx->buff = inram_malloc(32, SHA256_BUFF_SIZE);
    if (ctx->buff == NULL) {
        printf("sha256 init failed: buffer allocation failed\n");
        goto out;
    }

    ctx->first = 1;
    ctx->last = 0;
    ctx->idle = 1;

    if (cb) {
        ctx->queue = xQueueCreate(2, sizeof(struct queue_data));
        if (ctx->queue == NULL) {
            printf("sha256 init failed: queue creation failed\n");
            goto out;
        }

        ctx->sem = xSemaphoreCreateBinary();
        if (ctx->sem == NULL) {
            printf("sha256 init failed: semaphore creation failed\n");
            goto out;
        }

        int priority = uxTaskPriorityGet(NULL) + 1;
        if (xTaskCreate(sha256_task, "sha256_task", 256, ctx, priority, &ctx->task) != pdPASS) {
            printf("sha256 init failed: task creation failed\n");
            goto out;
        }
        ctx->async = 1;
    }

    ctx->cb = cb;
    ctx->user_data = user_data;

    return ctx;

out:
    if (ctx->buff) {
        inram_free(ctx->buff);
    }
    if (ctx->queue) {
        vQueueDelete(ctx->queue);
    }
    if (ctx->sem) {
        vSemaphoreDelete(ctx->sem);
    }
    if (ctx->task) {
        vTaskDelete(ctx->task);
    }
    inram_free(ctx);

    return NULL;
}

static struct sha256_ctx *sha256_async_ctx = NULL;

static void sha256_isr(void)
{
    if (sha256_async_ctx) {
        sha256_async_ctx->hw->REG_IRQ_CTRL_EN.bit.CRYPTO_IRQ_EN = 0;
        xSemaphoreGive(sha256_async_ctx->sem);
    }
}

int sha256_start(void *ctx)
{
    struct sha256_ctx *sha256_ctx = (struct sha256_ctx *)ctx;

    IP_AP_CFG->REG_CLK_CFG0.bit.ENA_CRYPTO_CLK = 0x1;
    IP_AP_CFG->REG_SW_RESET.bit.CRYPTO_RESET = 1;

    sha256_ctx->hw->REG_CONTROL.bit.MODE = 4;
    sha256_ctx->first = 1;
    sha256_ctx->buff_len = 0;

    memset(sha256_ctx->buff, 0, SHA256_BUFF_SIZE);

    if (sha256_ctx->async) {
        register_ISR(IRQ_HSU_VECTOR, sha256_isr, NULL);
        enable_IRQ(IRQ_HSU_VECTOR);
        sha256_async_ctx = sha256_ctx;
    }

    return 0;
}

static int sha256_update_internal(struct sha256_ctx *sha256_ctx, const uint8_t *data, uint32_t len)
{
    if (((uint32_t)data % 32) != 0) {
        printf("sha256 update failed: source not 32B aligned\n");
        return -1;
    }

    if (len == 0) {
        return 0;
    }

    HAL_FlushDCache_by_Addr((uint32_t *)data, len);
    sha256_ctx->hw->REG_CONTROL.bit.FIRST_BUFFER = sha256_ctx->first;
    sha256_ctx->hw->REG_SOURCE_ADDR.all = (uint32_t)data;
    sha256_ctx->hw->REG_LENGTH.all = len;
    sha256_ctx->hw->REG_STATUS_CLEAR.bit.DONE_CLEAR = 1;
    sha256_ctx->hw->REG_CONTROL.bit.LAST_BUFFER = sha256_ctx->last;
    sha256_ctx->hw->REG_IRQ_CTRL_EN.bit.CRYPTO_IRQ_EN = sha256_ctx->async ? 1 : 0;
    sha256_ctx->hw->REG_CONTROL.bit.START = 1;

    if (sha256_ctx->async == 0) {
        while (!sha256_ctx->hw->REG_STATUS_SET.bit.DONE_SET_SHA) {
        }
    } else {
        if (xSemaphoreTake(sha256_ctx->sem, pdMS_TO_TICKS(2000)) != pdTRUE) {
            printf("sha256 update timeout\n");
            __builtin_trap();
        }
    }

    if (sha256_ctx->first) {
        sha256_ctx->first = 0;
    }

    if (sha256_ctx->last) {
        sha256_ctx->last = 0;
    }

    return 0;
}

static int sha256_update_sync(void *ctx, const uint8_t *data, uint32_t len)
{
    struct sha256_ctx *sha256_ctx = (struct sha256_ctx *)ctx;
    if (data == NULL || len == 0) {
        return -1;
    }

    if (sha256_ctx->buff_len > 0) {
        if (sha256_update_internal(sha256_ctx, sha256_ctx->buff, sha256_ctx->buff_len) != 0) {
            return -1;
        }
        sha256_ctx->buff_len = 0;
    }

    int ops_len = len;
    int processed_len = 0;
    int n = ops_len / SHA256_CALC_ONCE_MAX_LEN;
    int r = ops_len % SHA256_CALC_ONCE_MAX_LEN;

    if (r == 0) {
        if (n > 0) {
            n--;
        }
    }

    while (n) {
        if (sha256_update_internal(sha256_ctx, data, SHA256_CALC_ONCE_MAX_LEN) != 0) {
            return -1;
        }
        data += SHA256_CALC_ONCE_MAX_LEN;
        n--;
        processed_len += SHA256_CALC_ONCE_MAX_LEN;
    }

    int remain = len - processed_len;
    r = remain % SHA256_BUFF_SIZE;

    if (remain > SHA256_BUFF_SIZE) {
        if (r == 0) {
            if (sha256_update_internal(sha256_ctx, data, remain - SHA256_BUFF_SIZE) != 0) {
                return -1;
            }
            data += remain - SHA256_BUFF_SIZE;
            processed_len += remain - SHA256_BUFF_SIZE;
        } else {
            if (sha256_update_internal(sha256_ctx, data, remain - r) != 0) {
                return -1;
            }
            processed_len += remain - r;
            data += remain - r;
        }
    }

    if ((len - processed_len) > SHA256_BUFF_SIZE) {
        printf("sha256 update failed3, len=%u, processed_len=%d, remain=%d\n",
               (unsigned)len, processed_len, remain);
        __builtin_trap();
    }

    memcpy(sha256_ctx->buff, data, len - processed_len);
    sha256_ctx->buff_len = len - processed_len;

    return 0;
}

int sha256_update(void *ctx, const void *data, uint32_t len)
{
    struct sha256_ctx *sha256_ctx = ctx;
    if (sha256_ctx->async == 0) {
        return sha256_update_sync(sha256_ctx, (const uint8_t *)data, len);
    }

    struct queue_data queue_data;
    queue_data.data = (uint8_t *)data;
    queue_data.len = len;
    xQueueSend(sha256_ctx->queue, &queue_data, portMAX_DELAY);

    return 0;
}

int sha256_final(void *ctx, uint8_t out[32])
{
    if (ctx == NULL || out == NULL) {
        printf("sha256_final invalid param\n");
        return -1;
    }

    struct sha256_ctx *sha256_ctx = (struct sha256_ctx *)ctx;

    if (sha256_ctx->async) {
        while (sha256_ctx->idle == 0 || uxQueueMessagesWaiting(sha256_ctx->queue) > 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            extern int boot_watchdog_feed(void);
            boot_watchdog_feed();
        }
        vTaskSuspend(sha256_ctx->task);
        sha256_ctx->hw->REG_IRQ_CTRL_EN.bit.CRYPTO_IRQ_EN = 0;
        disable_IRQ(IRQ_HSU_VECTOR);
        sha256_ctx->async = 0;
    }

    if (sha256_ctx->buff_len == 0) {
        printf("sha256_final buff_len is 0\n");
        return -1;
    }
    sha256_ctx->last = 1;
    sha256_update_internal(sha256_ctx, sha256_ctx->buff, sha256_ctx->buff_len);
    memcpy(out, (uint32_t *)(HSU_BASE + CRYPTO_HSU_SHA_TAB_OFFSET), 32);
    IP_AP_CFG->REG_CLK_CFG0.bit.ENA_CRYPTO_CLK = 0x0;

    sha256_ctx->last = 0;
    sha256_ctx->buff_len = 0;

    return 0;
}

void sha256_free(void *ctx)
{
    struct sha256_ctx *sha256_ctx = (struct sha256_ctx *)ctx;
    if (sha256_ctx) {
        if (sha256_ctx->task) {
            vTaskDelete(sha256_ctx->task);
        }
        if (sha256_ctx->queue) {
            vQueueDelete(sha256_ctx->queue);
        }
        if (sha256_ctx->sem) {
            vSemaphoreDelete(sha256_ctx->sem);
        }

        sha256_ctx->queue = NULL;
        sha256_ctx->task = NULL;
        sha256_ctx->sem = NULL;

        inram_free(sha256_ctx->buff);
        inram_free(sha256_ctx);
    }

    sha256_async_ctx = NULL;
}
