#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bt_audio_adapter.h"
#include "bt_audio_interface_virtual.h"
#include "bt_audio_session.h"
#include "lisa_device.h"
#include "lisa_hwtimer.h"
#include "semphr.h"
#include "task.h"

extern bt_audio_error_t bt_vintf_init(void);

static struct {
    bt_audio_adapter_event_ops_t *adapter_ops;
    int adapter_stop_calls;
    int session_start_calls;
    int session_stop_calls;
    bt_audio_error_t session_stop_result;
    size_t queued_bytes;
    int timer_start_calls;
    int timer_stop_calls;
    unsigned int sequence;
    unsigned int timer_stop_sequence;
    unsigned int session_stop_sequence;
    unsigned int session_start_sequence;
    unsigned int timer_start_sequence;
    TickType_t tick;
} s_fake;

static int s_session;
static int s_task;
static lisa_device_t s_timer_device;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,       \
                    __LINE__, #condition);                                   \
            return 1;                                                        \
        }                                                                    \
    } while (0)

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    return malloc(1);
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return malloc(1);
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t wait_ticks)
{
    (void)wait_ticks;
    return semaphore != NULL ? pdTRUE : pdFALSE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore)
{
    return semaphore != NULL ? pdTRUE : pdFALSE;
}

void vSemaphoreDelete(SemaphoreHandle_t semaphore)
{
    free(semaphore);
}

BaseType_t xTaskCreate(TaskFunction_t entry, const char *name,
                       uint32_t stack_depth, void *arg,
                       UBaseType_t priority, TaskHandle_t *created_task)
{
    (void)entry;
    (void)name;
    (void)stack_depth;
    (void)arg;
    (void)priority;
    *created_task = &s_task;
    return pdPASS;
}

void vTaskDelete(TaskHandle_t task)
{
    (void)task;
}

void vTaskDelay(TickType_t ticks)
{
    s_fake.tick += ticks;
}

TickType_t xTaskGetTickCount(void)
{
    return s_fake.tick;
}

void xTaskNotifyGive(TaskHandle_t task)
{
    (void)task;
}

void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *yield)
{
    (void)task;
    if (yield != NULL) {
        *yield = pdFALSE;
    }
}

uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t wait_ticks)
{
    (void)clear_on_exit;
    (void)wait_ticks;
    return 0;
}

lisa_device_t *lisa_device_get(const char *name)
{
    return name != NULL ? &s_timer_device : NULL;
}

int lisa_hwtimer_set_callback(lisa_device_t *dev, uint8_t channel,
                              lisa_hwtimer_callback_t callback,
                              void *user_data)
{
    (void)channel;
    (void)callback;
    (void)user_data;
    return dev != NULL ? 0 : -1;
}

int lisa_hwtimer_set_frequency(lisa_device_t *dev, uint8_t channel,
                               uint32_t freq_hz)
{
    (void)channel;
    (void)freq_hz;
    return dev != NULL ? 0 : -1;
}

int lisa_hwtimer_start(lisa_device_t *dev, uint8_t channel, uint32_t count,
                       lisa_hwtimer_mode_t mode)
{
    (void)channel;
    (void)count;
    (void)mode;
    if (dev == NULL) {
        return -1;
    }
    s_fake.timer_start_calls++;
    s_fake.timer_start_sequence = ++s_fake.sequence;
    return 0;
}

int lisa_hwtimer_stop(lisa_device_t *dev, uint8_t channel)
{
    (void)channel;
    if (dev == NULL) {
        return -1;
    }
    s_fake.timer_stop_calls++;
    s_fake.timer_stop_sequence = ++s_fake.sequence;
    return 0;
}

bt_audio_error_t bt_audio_framework_init(void)
{
    return BT_AUDIO_OK;
}

int bt_audio_adapter_registeer(bt_audio_adapter_event_ops_t *ops)
{
    s_fake.adapter_ops = ops;
    return 0;
}

int bt_audio_adapter_start_audio_stream(bt_audio_profile_e profile)
{
    aud_codec_info_t info = {
        .conidx = 1,
        .aud_type = AUD_TYPE_SBC,
        .aud_ch = 2,
        .aud_sample = 48000,
    };

    if (profile != BT_PROFILE_A2DP || s_fake.adapter_ops == NULL) {
        return -1;
    }
    s_fake.adapter_ops->bt_event_start(info);
    return 0;
}

int bt_audio_adapter_stop_audio_stream(bt_audio_profile_e profile)
{
    (void)profile;
    s_fake.adapter_stop_calls++;
    return 0;
}

bt_audio_profile_e bt_audio_adapter_get_profile(void)
{
    return BT_PROFILE_A2DP;
}

int bt_audio_adapter_send_frames(uint8_t conidx, const uint8_t *data,
                                 size_t frame_count, size_t total_bytes)
{
    (void)conidx;
    (void)data;
    (void)frame_count;
    (void)total_bytes;
    return 0;
}

size_t app_a2dp_get_media_peer_mtu(uint8_t conidx)
{
    (void)conidx;
    return 672U;
}

void app_avrcp_set_absolute_volume(uint8_t conidx, uint8_t volume)
{
    (void)conidx;
    (void)volume;
}

bt_audio_error_t bt_audio_session_create(const bt_audio_session_config_t *config,
                                         bt_audio_session_handle_t *session)
{
    if (config == NULL || session == NULL) {
        return BT_AUDIO_ERR_INVALID_PARAM;
    }
    *session = &s_session;
    return BT_AUDIO_OK;
}

bt_audio_error_t bt_audio_session_destroy(bt_audio_session_handle_t session)
{
    return session == &s_session ? BT_AUDIO_OK : BT_AUDIO_ERR_INVALID_PARAM;
}

bt_audio_error_t bt_audio_session_start(bt_audio_session_handle_t session,
                                        const bt_audio_codec_config_t *config)
{
    if (session != &s_session || config == NULL) {
        return BT_AUDIO_ERR_INVALID_PARAM;
    }
    s_fake.session_start_calls++;
    s_fake.session_start_sequence = ++s_fake.sequence;
    return BT_AUDIO_OK;
}

bt_audio_error_t bt_audio_session_stop(bt_audio_session_handle_t session)
{
    if (session != &s_session) {
        return BT_AUDIO_ERR_INVALID_PARAM;
    }
    s_fake.session_stop_calls++;
    s_fake.session_stop_sequence = ++s_fake.sequence;
    if (s_fake.session_stop_result == BT_AUDIO_OK) {
        s_fake.queued_bytes = 0U;
    }
    return s_fake.session_stop_result;
}

bt_audio_error_t bt_audio_session_get_codec_params(
    bt_audio_session_handle_t session, uint32_t *frame_duration_us,
    size_t *frame_size_bytes)
{
    if (session != &s_session || frame_duration_us == NULL ||
        frame_size_bytes == NULL) {
        return BT_AUDIO_ERR_INVALID_PARAM;
    }
    *frame_duration_us = 10000U;
    *frame_size_bytes = 128U;
    return BT_AUDIO_OK;
}

bt_audio_error_t bt_audio_session_capture_write_pcm(
    bt_audio_session_handle_t session, const void *data, size_t size)
{
    if (session != &s_session || data == NULL || size == 0U) {
        return BT_AUDIO_ERR_INVALID_PARAM;
    }
    s_fake.queued_bytes += size;
    return BT_AUDIO_OK;
}

bt_audio_error_t bt_audio_session_capture_write_frame(
    bt_audio_session_handle_t session, const void *data, size_t size)
{
    return bt_audio_session_capture_write_pcm(session, data, size);
}

bt_audio_error_t bt_audio_session_capture_read_frame(
    bt_audio_session_handle_t session, void *data, size_t size,
    size_t *read_size)
{
    (void)data;
    (void)size;
    if (session != &s_session || read_size == NULL) {
        return BT_AUDIO_ERR_INVALID_PARAM;
    }
    *read_size = 0U;
    return BT_AUDIO_OK;
}

bt_audio_error_t bt_audio_session_playback_write(
    bt_audio_session_handle_t session, const void *data, size_t size)
{
    return bt_audio_session_capture_write_pcm(session, data, size);
}

bt_audio_error_t bt_audio_session_capture_is_drained(
    bt_audio_session_handle_t session, bool *drained)
{
    if (session != &s_session || drained == NULL) {
        return BT_AUDIO_ERR_INVALID_PARAM;
    }
    *drained = s_fake.queued_bytes == 0U;
    return BT_AUDIO_OK;
}

static int test_discard_restarts_session_without_reopening_profile(void)
{
    const int16_t pcm[8] = {0};
    vintf_open_info_t info = {
        .type = VINTF_PROFILE_PLAYBACK,
    };

    memset(&s_fake, 0, sizeof(s_fake));
    CHECK(bt_vintf_init() == BT_AUDIO_OK);
    CHECK(vintf_profile_open(&info) == BT_AUDIO_OK);
    CHECK(vintf_profile_is_opened());
    CHECK(vintf_playback_write(pcm, sizeof(pcm)) == (int)sizeof(pcm));
    CHECK(s_fake.queued_bytes == sizeof(pcm));

    CHECK(vintf_playback_discard(500U) == BT_AUDIO_OK);
    CHECK(s_fake.session_stop_calls == 1);
    CHECK(s_fake.session_start_calls == 2);
    CHECK(s_fake.queued_bytes == 0U);
    CHECK(s_fake.timer_stop_calls == 1);
    CHECK(s_fake.timer_start_calls == 2);
    CHECK(s_fake.adapter_stop_calls == 0);
    CHECK(vintf_profile_is_opened());
    CHECK(s_fake.timer_stop_sequence < s_fake.session_stop_sequence);
    CHECK(s_fake.session_stop_sequence < s_fake.session_start_sequence);
    CHECK(s_fake.session_start_sequence < s_fake.timer_start_sequence);

    s_fake.session_stop_result = BT_AUDIO_ERR_TIMEOUT;
    CHECK(vintf_playback_discard(500U) == BT_AUDIO_ERR_TIMEOUT);
    CHECK(s_fake.session_stop_calls == 2);
    CHECK(s_fake.session_start_calls == 2);
    CHECK(!vintf_profile_is_opened());
    CHECK(s_fake.adapter_stop_calls == 0);
    return 0;
}

int main(void)
{
    return test_discard_restarts_session_without_reopening_profile();
}
