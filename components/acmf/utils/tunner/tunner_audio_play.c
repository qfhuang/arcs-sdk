#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "stream_buffer.h"
#include "task.h"
#include "projdefs.h"

#include "tuner/acomp_tuner.h"
#include "lisa_audio.h"
#include "lisa_device.h"
#include "sysutils.h"
#include "tunner_audio_output_policy.h"

#define TAG "tunner_audio"
#include "lisa_log.h"

#define TUNNER_AUDIO_DEVICE_NAME       "audio0"
#define TUNNER_AUDIO_BUFFER_COUNT      16
#define TUNNER_AUDIO_LEGACY_BUFFER_SAMPLES 512U
#define TUNNER_INPUT_CHANNEL           0
#define TUNNER_OUTPUT_CHANNEL          1
#define TUNNER_STREAM_BUFFER_SIZE      CONFIG_ACOMP_TUNER_STREAM_BUFFER_SIZE
#define TUNNER_STREAM_NUM_DESCS        CONFIG_ACOMP_TUNER_STREAM_NUM_DESCS
#define TUNNER_FRAME_SAMPLES           256U
#define TUNNER_FRAME_BYTES             (TUNNER_FRAME_SAMPLES * sizeof(int16_t))
#define TUNNER_DIRECT_TAIL_BYTES       TUNNER_FRAME_BYTES
#define TUNNER_OUTPUT_PREBUFFER_BYTES  4096U
#define TUNNER_OUTPUT_CACHE_BYTES      8192U
#define TUNNER_OUTPUT_FLUSH_CHUNK_BYTES 2048U
#define TUNNER_LOCAL_CACHE_BYTES       (192U * 1024U)
#define TUNNER_TASK_STACK_SIZE         4096
#define TUNNER_TASK_PRIORITY           8
#define TUNNER_TASK_WAIT_MS            5
#define TUNNER_STOP_RETRY_DELAY_MS     50
#define TUNNER_TASK_STOP_WAIT_MS       5000
#define TUNNER_RX_STALL_MS             500
#define TUNNER_RX_STALL_MS_DIRECT      2500
#define TUNNER_WRITE_TIMEOUT_MS        500
#define TUNNER_PARAM_OVERRIDE_BYTES    512
#define TUNNER_OUTPUT_ANALOG_GAIN_DB   0
#define TUNNER_OUTPUT_DIGITAL_GAIN_DB  (-12)
#define TUNNER_OUTPUT_MUTE_GAIN_DB     (-113)
#define TUNNER_SEEK_FADE_MAX_STEPS     10U

typedef struct {
    SemaphoreHandle_t lock;
    SemaphoreHandle_t rx_sem;
    TaskHandle_t task;
    StreamBufferHandle_t pcm_cache;
    StaticStreamBuffer_t pcm_cache_struct;
    lisa_device_t *audio_dev;
    uint32_t audio_sample_rate;
    uint32_t tuner_sample_rate;
    bool tuner_inited;
    bool stream_enabled;
    bool tuner_started;
    bool audio_started;
    bool running;
    bool stop_requested;
    bool bypass_active;
    bool direct_mode;
    bool rx_started;
    bool output_started;
    bool seek_fade_in_pending;
    bool trace_input_logged;
    bool trace_tx_logged;
    bool trace_rx_logged;
    bool trace_dac_logged;
    uint32_t pending_len;
    uint32_t direct_pending_len;
    uint32_t output_pending_len;
    uint32_t seek_fade_in_ms;
    uint32_t param_override_len;
    bool param_override_valid;
    TickType_t last_rx_tick;
    uint16_t inflight_output[TUNNER_STREAM_NUM_DESCS * 2];
    uint16_t inflight_head;
    uint16_t inflight_tail;
    uint16_t inflight_count;
} tunner_audio_ctx_t;

static tunner_audio_ctx_t g_tunner_audio;

__psram_bss__ static uint8_t g_tunner_pcm_cache[TUNNER_LOCAL_CACHE_BYTES];
__psram_bss__ static uint8_t g_tunner_pending[TUNNER_STREAM_BUFFER_SIZE];
__psram_bss__ static uint8_t g_tunner_direct_pending[TUNNER_DIRECT_TAIL_BYTES];
__psram_bss__ static uint8_t g_tunner_output_pending[TUNNER_OUTPUT_CACHE_BYTES];
__psram_bss__ static uint8_t g_tunner_param_override[TUNNER_PARAM_OVERRIDE_BYTES];

static void tunner_audio_inflight_reset(void);
static int tunner_audio_stop_audio_output(void);

static uint16_t tunner_audio_play_buffer_samples(uint32_t sample_rate)
{
#if CONFIG_ACMF_TUNNER_AUDIO_BUFFER_MS > 0
    return tunner_audio_buffer_samples(sample_rate,
                                       CONFIG_ACMF_TUNNER_AUDIO_BUFFER_MS);
#else
    (void)sample_rate;
    return TUNNER_AUDIO_LEGACY_BUFFER_SAMPLES;
#endif
}

static uint32_t tunner_audio_align_down(uint32_t len)
{
    return len - (len % TUNNER_FRAME_BYTES);
}

static uint32_t tunner_audio_align_up(uint32_t len)
{
    if ((len % TUNNER_FRAME_BYTES) == 0U) {
        return len;
    }

    return len + (TUNNER_FRAME_BYTES - (len % TUNNER_FRAME_BYTES));
}

static void tunner_audio_session_reset_locked(void)
{
    if (g_tunner_audio.pcm_cache != NULL) {
        xStreamBufferReset(g_tunner_audio.pcm_cache);
    }

    g_tunner_audio.pending_len = 0;
    g_tunner_audio.direct_pending_len = 0;
    g_tunner_audio.output_pending_len = 0;
    g_tunner_audio.last_rx_tick = 0;
    g_tunner_audio.rx_started = false;
    g_tunner_audio.output_started = false;
    g_tunner_audio.trace_input_logged = false;
    g_tunner_audio.trace_tx_logged = false;
    g_tunner_audio.trace_rx_logged = false;
    g_tunner_audio.trace_dac_logged = false;
    g_tunner_audio.bypass_active = false;
    g_tunner_audio.stop_requested = false;
    tunner_audio_inflight_reset();
}

static uint32_t tunner_audio_stall_timeout_ms(void)
{
    return g_tunner_audio.direct_mode ? TUNNER_RX_STALL_MS_DIRECT : TUNNER_RX_STALL_MS;
}

static lisa_audio_rate_t tunner_audio_rate_from_hz(uint32_t sample_rate)
{
    switch (sample_rate) {
    case 8000:
        return LISA_AUDIO_RATE_8K;
    case 16000:
        return LISA_AUDIO_RATE_16K;
    case 24000:
        return LISA_AUDIO_RATE_24K;
    case 32000:
        return LISA_AUDIO_RATE_32K;
    case 48000:
        return LISA_AUDIO_RATE_48K;
    default:
        return (lisa_audio_rate_t)-1;
    }
}

bool tunner_audio_play_supports_sample_rate(uint32_t sample_rate)
{
    return (int)tunner_audio_rate_from_hz(sample_rate) >= 0;
}

static void tunner_audio_ramp_gain_locked(int8_t start_db, int8_t end_db,
                                          uint32_t fade_ms,
                                          const char *direction)
{
    uint32_t steps = fade_ms;
    uint32_t step_ms;

    if (g_tunner_audio.audio_dev == NULL || fade_ms == 0U) {
        return;
    }
    if (steps > TUNNER_SEEK_FADE_MAX_STEPS) {
        steps = TUNNER_SEEK_FADE_MAX_STEPS;
    }
    step_ms = fade_ms / steps;
    if (step_ms == 0U) {
        step_ms = 1U;
    }

    for (uint32_t step = 1U; step <= steps; ++step) {
        lisa_audio_gain_t gain = {
            .analog_gain = TUNNER_OUTPUT_ANALOG_GAIN_DB,
            .digital_gain = tunner_audio_fade_gain_db(
                start_db, end_db, step, steps),
        };
        int ret = lisa_audio_play_set_gain(g_tunner_audio.audio_dev, &gain);

        if (ret != LISA_DEVICE_OK) {
            LISA_LOGW(TAG, "seek %s gain failed: step=%u ret=%d",
                      direction, step, ret);
        }
        vTaskDelay(pdMS_TO_TICKS(step_ms));
    }
}

static void tunner_audio_event_callback(uint32_t event, void *event_data,
                                        uint32_t event_data_len, void *priv)
{
    (void)event_data;
    (void)event_data_len;
    (void)priv;

    if ((event & TUNER_CB_EVENT_STREAM_UPDATE) && g_tunner_audio.rx_sem) {
        xSemaphoreGive(g_tunner_audio.rx_sem);
    }
}

static int tunner_audio_output_write_direct(const void *data, uint32_t len)
{
    int ret;

    if (g_tunner_audio.audio_dev == NULL || !g_tunner_audio.audio_started ||
        data == NULL || len == 0) {
        return -1;
    }

    ret = lisa_audio_play_write(g_tunner_audio.audio_dev, data,
                                len / sizeof(int16_t));
    if (!g_tunner_audio.trace_dac_logged) {
        LISA_LOGI(TAG, "first physical DAC write: bytes=%u samples=%u ret=%d",
                  len, len / (uint32_t)sizeof(int16_t), ret);
        g_tunner_audio.trace_dac_logged = true;
    }
    if (ret > 0 && g_tunner_audio.seek_fade_in_pending) {
        tunner_audio_ramp_gain_locked(TUNNER_OUTPUT_MUTE_GAIN_DB,
                                      TUNNER_OUTPUT_DIGITAL_GAIN_DB,
                                      g_tunner_audio.seek_fade_in_ms,
                                      "fade-in");
        g_tunner_audio.seek_fade_in_pending = false;
        g_tunner_audio.seek_fade_in_ms = 0U;
    }
    return ret;
}

static int tunner_audio_output_flush_locked(bool force_flush, bool flush_all)
{
    uint32_t write_quantum_bytes =
        (uint32_t)tunner_audio_play_buffer_samples(
            g_tunner_audio.audio_sample_rate) * sizeof(int16_t);
    uint32_t flush_len = (uint32_t)tunner_audio_output_flush_budget_bytes(
        g_tunner_audio.output_pending_len,
        g_tunner_audio.output_started,
        TUNNER_OUTPUT_PREBUFFER_BYTES,
        TUNNER_OUTPUT_FLUSH_CHUNK_BYTES,
        write_quantum_bytes,
        force_flush,
        flush_all);
    int ret;

    if (flush_len == 0U) {
        return 0;
    }

    if (!g_tunner_audio.output_started) {
        g_tunner_audio.output_started = true;
        LISA_LOGI(TAG, "processed playback start, prebuffer=%u bytes",
                  g_tunner_audio.output_pending_len);
    }

    ret = tunner_audio_output_write_direct(g_tunner_output_pending, flush_len);
    if (ret < 0) {
        return ret;
    }

    g_tunner_audio.output_pending_len -= flush_len;
    if (g_tunner_audio.output_pending_len > 0U) {
        memmove(g_tunner_output_pending,
                &g_tunner_output_pending[flush_len],
                g_tunner_audio.output_pending_len);
    }

    return 1;
}

static int tunner_audio_output_prepare(uint32_t sample_rate)
{
    lisa_audio_rate_t rate = tunner_audio_rate_from_hz(sample_rate);
    uint16_t buffer_samples;
    if ((int)rate < 0) {
        LISA_LOGE(TAG, "unsupported sample_rate=%u", sample_rate);
        return -1;
    }

    if (g_tunner_audio.audio_dev == NULL) {
        g_tunner_audio.audio_dev = lisa_device_get(TUNNER_AUDIO_DEVICE_NAME);
        if ((g_tunner_audio.audio_dev == NULL) ||
            !lisa_device_ready(g_tunner_audio.audio_dev)) {
            LISA_LOGE(TAG, "%s device not ready", TUNNER_AUDIO_DEVICE_NAME);
            g_tunner_audio.audio_dev = NULL;
            return -1;
        }
    }

    if (g_tunner_audio.audio_started &&
        g_tunner_audio.audio_sample_rate == sample_rate) {
        return 0;
    }

    if (g_tunner_audio.audio_started) {
        int stop_ret = tunner_audio_stop_audio_output();
        if (stop_ret != 0) {
            return stop_ret;
        }
    }

    buffer_samples = tunner_audio_play_buffer_samples(sample_rate);

    lisa_audio_play_config_t play_config = {
        .format = {
            .sample_rate = rate,
            .channels = LISA_AUDIO_CH_LEFT,
            .sample_bits = LISA_AUDIO_BIT_16,
        },
        .gain = {
            .analog_gain = TUNNER_OUTPUT_ANALOG_GAIN_DB,
            .digital_gain = g_tunner_audio.seek_fade_in_pending ?
                TUNNER_OUTPUT_MUTE_GAIN_DB : TUNNER_OUTPUT_DIGITAL_GAIN_DB,
        },
        .buffer_count = TUNNER_AUDIO_BUFFER_COUNT,
        .buffer_samples = buffer_samples,
    };

    int ret = lisa_audio_play_config(g_tunner_audio.audio_dev, &play_config);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(TAG, "play config failed: %d", ret);
        return ret;
    }

    ret = lisa_audio_play_start(g_tunner_audio.audio_dev);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(TAG, "play start failed: %d", ret);
        return ret;
    }

    g_tunner_audio.audio_started = true;
    g_tunner_audio.audio_sample_rate = sample_rate;
    LISA_LOGI(TAG, "audio0 playback configured and started: rate=%u buffers=%u samples=%u",
              sample_rate, TUNNER_AUDIO_BUFFER_COUNT, buffer_samples);
    return 0;
}

static int tunner_audio_prepare_tuner(uint32_t sample_rate)
{
    int ret;
    bool init_this_round = false;
    bool stream_this_round = false;

    if (g_tunner_audio.rx_sem == NULL) {
        g_tunner_audio.rx_sem = xSemaphoreCreateBinary();
        if (g_tunner_audio.rx_sem == NULL) {
            LISA_LOGE(TAG, "create rx semaphore failed");
            return -1;
        }
    }

    if (!g_tunner_audio.tuner_inited) {
        ret = acomp_tuner_init();
        if (ret != 0) {
            LISA_LOGE(TAG, "acomp_tuner_init failed: %d", ret);
            return ret;
        }

        ret = acomp_tuner_add_callback(TUNER_CB_EVENT_STREAM_UPDATE,
                                       tunner_audio_event_callback, NULL);
        if (ret != 0) {
            LISA_LOGE(TAG, "acomp_tuner_add_callback failed: %d", ret);
            goto err_cleanup;
        }
        init_this_round = true;
        g_tunner_audio.tuner_inited = true;
    }

    if (!g_tunner_audio.stream_enabled) {
        acomp_stream_chn_create_desc_t input_desc = {
            .cname = "scanpen.tunner.in",
            .direction = ACOMP_STREAM_DIRECTION_M2R,
            .index = TUNNER_INPUT_CHANNEL,
            .buffer_size = TUNNER_STREAM_BUFFER_SIZE,
            .num_descs = TUNNER_STREAM_NUM_DESCS,
            /* AP tuner polls this input after enable; avoid synchronous
             * stream_update on every submitted frame. */
            .kick_policy = 0,
        };
        ret = acomp_tuner_stream_ch_enable(TUNNER_INPUT_CHANNEL, &input_desc);
        if (ret != 0) {
            LISA_LOGE(TAG, "enable tuner input channel failed: %d", ret);
            goto err_remove_cb;
        }

        acomp_stream_chn_create_desc_t output_desc = {
            .cname = "scanpen.tunner.out",
            .direction = ACOMP_STREAM_DIRECTION_R2M,
            .index = TUNNER_OUTPUT_CHANNEL,
            .buffer_size = TUNNER_STREAM_BUFFER_SIZE,
            .num_descs = TUNNER_STREAM_NUM_DESCS,
            .kick_policy = 1,
        };
        ret = acomp_tuner_stream_ch_enable(TUNNER_OUTPUT_CHANNEL, &output_desc);
        if (ret != 0) {
            LISA_LOGE(TAG, "enable tuner output channel failed: %d", ret);
            acomp_tuner_stream_ch_disable(TUNNER_INPUT_CHANNEL);
            goto err_remove_cb;
        }

        g_tunner_audio.stream_enabled = true;
        stream_this_round = true;
    }

    if (!g_tunner_audio.tuner_started) {
        ret = acomp_tuner_start();
        if (ret != 0) {
            LISA_LOGE(TAG, "acomp_tuner_start failed: %d", ret);
            goto err_disable_streams;
        }
        g_tunner_audio.tuner_started = true;
    }

    ret = acomp_tuner_set_samplerate((float)sample_rate);
    if (ret != 0) {
        LISA_LOGE(TAG, "acomp_tuner_set_samplerate failed: %d", ret);
        goto err_stop;
    }

    ret = acomp_tuner_set_volume(1.0f);
    if (ret != 0) {
        LISA_LOGE(TAG, "acomp_tuner_set_volume failed: %d", ret);
        goto err_stop;
    }

    if (g_tunner_audio.param_override_valid) {
        ret = acomp_tuner_set_param(g_tunner_param_override,
                                    g_tunner_audio.param_override_len);
        if (ret != 0) {
            LISA_LOGE(TAG, "acomp_tuner_set_param failed: %d", ret);
            goto err_stop;
        }
    }

    ret = acomp_tuner_enable(1);
    if (ret != 0) {
        LISA_LOGE(TAG, "acomp_tuner_enable failed: %d", ret);
        goto err_stop;
    }

    g_tunner_audio.tuner_sample_rate = sample_rate;
    LISA_LOGI(TAG, "tuner ready: rate=%u param_override=%u len=%u",
              sample_rate, g_tunner_audio.param_override_valid ? 1U : 0U,
              g_tunner_audio.param_override_len);
    return 0;

err_stop:
    if (g_tunner_audio.tuner_started) {
        acomp_tuner_stop();
        g_tunner_audio.tuner_started = false;
    }
    if (stream_this_round && g_tunner_audio.stream_enabled) {
        acomp_tuner_stream_ch_disable(TUNNER_OUTPUT_CHANNEL);
        acomp_tuner_stream_ch_disable(TUNNER_INPUT_CHANNEL);
        g_tunner_audio.stream_enabled = false;
    }
err_disable_streams:
err_remove_cb:
    if (init_this_round) {
        acomp_tuner_remove_callback(tunner_audio_event_callback);
        g_tunner_audio.tuner_inited = false;
    }
err_cleanup:
    if (init_this_round) {
        acomp_tuner_cleanup();
    }
    return -1;
}

static void tunner_audio_inflight_reset(void)
{
    g_tunner_audio.inflight_head = 0;
    g_tunner_audio.inflight_tail = 0;
    g_tunner_audio.inflight_count = 0;
}

static void tunner_audio_play_pending_direct(void)
{
    (void)tunner_audio_output_flush_locked(true, true);

    if (g_tunner_audio.pending_len > 0U) {
        (void)tunner_audio_output_write_direct(g_tunner_pending, g_tunner_audio.pending_len);
        g_tunner_audio.pending_len = 0;
    }

    if (g_tunner_audio.pcm_cache == NULL) {
        return;
    }

    while (xStreamBufferBytesAvailable(g_tunner_audio.pcm_cache) > 0U) {
        size_t read_len = xStreamBufferReceive(g_tunner_audio.pcm_cache,
                                               g_tunner_pending,
                                               sizeof(g_tunner_pending), 0);
        if (read_len == 0U) {
            break;
        }
        if ((read_len & 0x1U) != 0U) {
            read_len -= 1U;
        }
        if (read_len > 0U) {
            (void)tunner_audio_output_write_direct(g_tunner_pending, (uint32_t)read_len);
        }
    }
}

static bool tunner_audio_inflight_push(uint16_t output_len)
{
    uint16_t size = (uint16_t)(sizeof(g_tunner_audio.inflight_output) /
                               sizeof(g_tunner_audio.inflight_output[0]));
    if (g_tunner_audio.inflight_count >= size) {
        return false;
    }

    g_tunner_audio.inflight_output[g_tunner_audio.inflight_tail] = output_len;
    g_tunner_audio.inflight_tail = (uint16_t)((g_tunner_audio.inflight_tail + 1U) % size);
    g_tunner_audio.inflight_count++;
    return true;
}

static uint32_t tunner_audio_inflight_pop(void)
{
    uint16_t size = (uint16_t)(sizeof(g_tunner_audio.inflight_output) /
                               sizeof(g_tunner_audio.inflight_output[0]));
    uint16_t output_len;

    if (g_tunner_audio.inflight_count == 0U) {
        return TUNNER_FRAME_BYTES;
    }

    output_len = g_tunner_audio.inflight_output[g_tunner_audio.inflight_head];
    g_tunner_audio.inflight_head = (uint16_t)((g_tunner_audio.inflight_head + 1U) % size);
    g_tunner_audio.inflight_count--;
    return output_len;
}

static int tunner_audio_drain_available(void)
{
    int ret = 0;
    uint32_t total_drained = 0;
    bool flushed = false;

    while (1) {
        uint32_t rx_len = 0;
        uint16_t rx_desc_idx = 0;
        void *rx_buf = acomp_tuner_stream_rx_buffer_get(TUNNER_OUTPUT_CHANNEL,
                                                        &rx_len, &rx_desc_idx);
        if (rx_buf == NULL) {
            break;
        }

        if (rx_len == 0) {
            acomp_tuner_stream_rx_buffer_release(TUNNER_OUTPUT_CHANNEL,
                                                 rx_desc_idx, rx_len, rx_buf);
            continue;
        }

        if (!g_tunner_audio.trace_rx_logged) {
            LISA_LOGI(TAG, "first AP processed PCM received: bytes=%u desc=%u inflight=%u",
                      rx_len, rx_desc_idx, g_tunner_audio.inflight_count);
            g_tunner_audio.trace_rx_logged = true;
        }

        if ((g_tunner_audio.output_pending_len + rx_len) > sizeof(g_tunner_output_pending)) {
            int flush_ret = tunner_audio_output_flush_locked(true, false);
            if (flush_ret < 0) {
                LISA_LOGW(TAG, "audio write failed, pending=%u",
                          g_tunner_audio.output_pending_len);
                acomp_tuner_stream_rx_buffer_release(TUNNER_OUTPUT_CHANNEL,
                                                     rx_desc_idx, rx_len, rx_buf);
                return flush_ret;
            }
            if (flush_ret > 0) {
                flushed = true;
            }
        }

        if ((g_tunner_audio.output_pending_len + rx_len) > sizeof(g_tunner_output_pending)) {
            LISA_LOGW(TAG, "processed pcm buffer full, rx=%u pending=%u",
                      rx_len, g_tunner_audio.output_pending_len);
            acomp_tuner_stream_rx_buffer_release(TUNNER_OUTPUT_CHANNEL,
                                                 rx_desc_idx, rx_len, rx_buf);
            return 1;
        }

        memcpy(&g_tunner_output_pending[g_tunner_audio.output_pending_len], rx_buf, rx_len);
        g_tunner_audio.output_pending_len += rx_len;
        total_drained += rx_len;

        g_tunner_audio.rx_started = true;
        g_tunner_audio.last_rx_tick = xTaskGetTickCount();

        /* Drain inflight queue proportionally */
        if (g_tunner_audio.inflight_count > 0) {
            tunner_audio_inflight_pop();
        }

        acomp_tuner_stream_rx_buffer_release(TUNNER_OUTPUT_CHANNEL,
                                             rx_desc_idx, rx_len, rx_buf);
    }

    ret = tunner_audio_output_flush_locked(false, false);
    if (ret < 0) {
        return ret;
    }
    if (ret > 0) {
        flushed = true;
    }

    return (total_drained > 0U || flushed) ? 1 : 0;
}

static int tunner_audio_process_frame(const uint8_t *data, uint32_t input_len,
                                      uint32_t output_len)
{
    uint32_t tx_len = 0;
    uint16_t tx_desc_idx = 0;
    bool starts_inflight_batch;
    void *tx_buf;

    tx_buf = acomp_tuner_stream_tx_buffer_alloc(TUNNER_INPUT_CHANNEL, &tx_len,
                                                &tx_desc_idx);
    if (tx_buf == NULL || tx_len < input_len) {
        return 1;
    }

    memcpy(tx_buf, data, input_len);
    if (acomp_tuner_stream_tx_buffer_submit(TUNNER_INPUT_CHANNEL, tx_buf,
                                            input_len, tx_desc_idx) != 0) {
        LISA_LOGE(TAG, "submit tuner tx buffer failed");
        return -1;
    }

    if (!g_tunner_audio.trace_tx_logged) {
        LISA_LOGI(TAG, "first PCM submitted to AP tuner: bytes=%u output=%u desc=%u",
                  input_len, output_len, tx_desc_idx);
        g_tunner_audio.trace_tx_logged = true;
    }

    starts_inflight_batch = g_tunner_audio.inflight_count == 0U;
    if (!tunner_audio_inflight_push((uint16_t)output_len)) {
        LISA_LOGW(TAG, "inflight queue full");
        return -1;
    }
    if (starts_inflight_batch) {
        /* A persistent DAC reference can keep the tuner alive between media
         * streams. Measure a stall from this request, not the previous
         * stream's last response. */
        g_tunner_audio.last_rx_tick = xTaskGetTickCount();
    }

    /* Direct writes do not pass through tunner_audio_play_write(), so they
     * must wake the single consumer explicitly after submitting a frame. */
    if (g_tunner_audio.rx_sem != NULL) {
        xSemaphoreGive(g_tunner_audio.rx_sem);
    }

    return 0;
}

static int tunner_audio_process_frame_direct_locked(const uint8_t *data,
                                                    uint32_t input_len,
                                                    uint32_t output_len)
{
    /* Keep output draining in tunner_play so playback stays single-consumer. */
    return tunner_audio_process_frame(data, input_len, output_len);
}

static int tunner_audio_flush_direct_pending_locked(void)
{
    uint32_t input_len;

    if (g_tunner_audio.direct_pending_len == 0U) {
        return 0;
    }

    input_len = tunner_audio_align_up(g_tunner_audio.direct_pending_len);
    if (input_len > sizeof(g_tunner_direct_pending)) {
        input_len = sizeof(g_tunner_direct_pending);
    }

    memset(&g_tunner_direct_pending[g_tunner_audio.direct_pending_len],
           0, input_len - g_tunner_audio.direct_pending_len);

    if (tunner_audio_process_frame_direct_locked(g_tunner_direct_pending,
                                                 input_len,
                                                 g_tunner_audio.direct_pending_len) != 0) {
        return 1;
    }

    g_tunner_audio.direct_pending_len = 0U;
    return 0;
}

static uint32_t tunner_audio_direct_write_locked(const uint8_t *data, uint32_t len)
{
    uint32_t written = 0;

    if (data == NULL || len == 0U) {
        return 0;
    }

    if (g_tunner_audio.direct_pending_len > 0U) {
        uint32_t copy_len = TUNNER_DIRECT_TAIL_BYTES - g_tunner_audio.direct_pending_len;

        if (copy_len > len) {
            copy_len = len;
        }

        memcpy(&g_tunner_direct_pending[g_tunner_audio.direct_pending_len], data, copy_len);
        g_tunner_audio.direct_pending_len += copy_len;
        written += copy_len;
        data += copy_len;
        len -= copy_len;

        if (g_tunner_audio.direct_pending_len == TUNNER_DIRECT_TAIL_BYTES) {
            if (tunner_audio_process_frame_direct_locked(g_tunner_direct_pending,
                                                        TUNNER_DIRECT_TAIL_BYTES,
                                                        TUNNER_DIRECT_TAIL_BYTES) != 0) {
                return written;
            }
            g_tunner_audio.direct_pending_len = 0U;
        }
    }

    while (len >= TUNNER_FRAME_BYTES) {
        uint32_t chunk_len = tunner_audio_align_down(len);

        if (chunk_len > TUNNER_STREAM_BUFFER_SIZE) {
            chunk_len = tunner_audio_align_down(TUNNER_STREAM_BUFFER_SIZE);
        }

        if (chunk_len == 0U) {
            break;
        }

        if (tunner_audio_process_frame_direct_locked(data, chunk_len, chunk_len) != 0) {
            return written;
        }

        written += chunk_len;
        data += chunk_len;
        len -= chunk_len;
    }

    if (len > 0U) {
        memcpy(g_tunner_direct_pending, data, len);
        g_tunner_audio.direct_pending_len = len;
        written += len;
    }

    return written;
}

static void tunner_audio_abort_session(void)
{
    tunner_audio_session_reset_locked();

    if (g_tunner_audio.tuner_started) {
        acomp_tuner_enable(0);
        acomp_tuner_stop();
        g_tunner_audio.tuner_started = false;
    }
    g_tunner_audio.tuner_sample_rate = 0;
}

static void tunner_audio_stop_tuner_only(void)
{
    if (g_tunner_audio.tuner_started) {
        acomp_tuner_enable(0);
        acomp_tuner_stop();
        g_tunner_audio.tuner_started = false;
    }
    g_tunner_audio.tuner_sample_rate = 0;
}

static void tunner_audio_destroy_streams(void)
{
    if (!g_tunner_audio.stream_enabled) {
        return;
    }

    acomp_tuner_stream_ch_disable(TUNNER_OUTPUT_CHANNEL);
    acomp_tuner_stream_ch_disable(TUNNER_INPUT_CHANNEL);
    g_tunner_audio.stream_enabled = false;
}

static int tunner_audio_stop_audio_output(void)
{
    if (g_tunner_audio.audio_dev == NULL || !g_tunner_audio.audio_started) {
        return 0;
    }

    int flush_ret = lisa_audio_play_flush(g_tunner_audio.audio_dev);
    if (flush_ret != LISA_DEVICE_OK) {
        LISA_LOGW(TAG, "audio flush during stop failed: %d", flush_ret);
    }

    int ret = lisa_audio_play_stop(g_tunner_audio.audio_dev);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(TAG, "audio stop failed: %d", ret);
        return ret;
    }

    g_tunner_audio.audio_started = false;
    g_tunner_audio.audio_sample_rate = 0;
    return 0;
}

static int tunner_audio_stop_session(bool destroy_streams, bool stop_audio)
{
    int ret = 0;

    tunner_audio_abort_session();
    g_tunner_audio.seek_fade_in_pending = false;
    g_tunner_audio.seek_fade_in_ms = 0U;
    if (destroy_streams) {
        tunner_audio_destroy_streams();
    }
    if (stop_audio) {
        ret = tunner_audio_stop_audio_output();
        if (ret != 0) {
            /* Keep the request set so a live worker can retry the stop. */
            g_tunner_audio.stop_requested = true;
            if (g_tunner_audio.rx_sem != NULL) {
                xSemaphoreGive(g_tunner_audio.rx_sem);
            }
        }
    }

    return ret;
}

static int tunner_audio_flush_pending_locked(void)
{
    int ret = 0;
    uint32_t input_len;

    if (g_tunner_audio.pending_len == 0) {
        return 0;
    }

    uint32_t output_len = g_tunner_audio.pending_len;
    input_len = tunner_audio_align_up(output_len);
    if (input_len > sizeof(g_tunner_pending)) {
        input_len = sizeof(g_tunner_pending);
    }

    memset(&g_tunner_pending[output_len], 0, input_len - output_len);
    ret = tunner_audio_process_frame(g_tunner_pending, input_len, output_len);
    if (ret == 0) {
        g_tunner_audio.pending_len = 0;
    }
    return ret;
}

static bool tunner_audio_worker_has_work(void)
{
    if (g_tunner_audio.stop_requested ||
        g_tunner_audio.pending_len > 0U ||
        g_tunner_audio.direct_pending_len > 0U ||
        g_tunner_audio.output_pending_len > 0U ||
        g_tunner_audio.inflight_count > 0U) {
        return true;
    }

    return g_tunner_audio.pcm_cache != NULL &&
           xStreamBufferBytesAvailable(g_tunner_audio.pcm_cache) > 0U;
}

static void tunner_audio_task(void *arg)
{
    (void)arg;

    while (1) {
        bool worked = false;
        int drain_ret;
        bool locked = false;

        if (!g_tunner_audio.running) {
            break;
        }

        /* A tuner object is created during EQ initialization and remains
         * alive between media sessions. Do not poll RX_GET in that idle
         * state; PCM writes, tuner callbacks, stop and deinit all signal
         * rx_sem and wake this worker when there is real work. */
        if (!tunner_audio_worker_has_work()) {
            if (g_tunner_audio.rx_sem != NULL) {
                if (xSemaphoreTake(g_tunner_audio.rx_sem, portMAX_DELAY) != pdPASS) {
                    continue;
                }
            } else {
                vTaskDelay(pdMS_TO_TICKS(TUNNER_TASK_WAIT_MS));
                continue;
            }
        }

        if (g_tunner_audio.lock != NULL &&
            xSemaphoreTake(g_tunner_audio.lock, pdMS_TO_TICKS(TUNNER_TASK_WAIT_MS)) == pdPASS) {
            locked = true;
        }

        if (!locked) {
            if (g_tunner_audio.rx_sem != NULL) {
                (void)xSemaphoreTake(g_tunner_audio.rx_sem, pdMS_TO_TICKS(TUNNER_TASK_WAIT_MS));
            } else {
                vTaskDelay(pdMS_TO_TICKS(TUNNER_TASK_WAIT_MS));
            }
            continue;
        }

        if (g_tunner_audio.stop_requested) {
            int stop_ret = tunner_audio_stop_session(false, true);

            xSemaphoreGive(g_tunner_audio.lock);
            if (stop_ret != 0) {
                vTaskDelay(pdMS_TO_TICKS(TUNNER_STOP_RETRY_DELAY_MS));
            }
            continue;
        }

        drain_ret = tunner_audio_drain_available();
        if (drain_ret < 0) {
            LISA_LOGW(TAG, "drain processed pcm failed: %d", drain_ret);
        } else if (drain_ret > 0) {
            /* 只有真的排出了数据才算"干了活"。
             *
             * 这里原本还有 `|| inflight_count > 0`：只要有帧在 AP 那边处理中就
             * 算干了活。但播放期间 inflight 恒大于 0，于是循环尾部永远走
             * taskYIELD() 那条分支立刻重来，把"等 AP 回包"的整段时间变成忙轮询。
             * 板上实测该线程在播放稳态占 16.5~17.4% CPU，且优先级 8 高于视频
             * 渲染链路，既费 CPU 又抢占。
             *
             * 回包和新 PCM 两个方向都有现成的唤醒信号（AP 的
             * TUNER_CB_EVENT_STREAM_UPDATE 与推流侧都会 give rx_sem），所以
             * 无事可做时直接落到循环尾部阻塞等 rx_sem 即可，不会漏事件：
             * rx_sem 是二值信号量，未等待时 give 的令牌会保留。 */
            worked = true;
        }

        while (g_tunner_audio.pending_len < sizeof(g_tunner_pending) &&
               xStreamBufferBytesAvailable(g_tunner_audio.pcm_cache) > 0) {
            size_t space = sizeof(g_tunner_pending) - g_tunner_audio.pending_len;
            size_t read_len = xStreamBufferReceive(g_tunner_audio.pcm_cache,
                                                   &g_tunner_pending[g_tunner_audio.pending_len],
                                                   space, 0);
            if (read_len == 0) {
                break;
            }

            g_tunner_audio.pending_len += (uint32_t)read_len;
            worked = true;
        }

        while (g_tunner_audio.pending_len >= TUNNER_FRAME_BYTES) {
            uint32_t submit_len = tunner_audio_align_down(g_tunner_audio.pending_len);
            int ret;

            if (submit_len == 0U) {
                break;
            }

            ret = tunner_audio_process_frame(g_tunner_pending, submit_len, submit_len);
            if (ret > 0) {
                /* Stream buffer full, drain output first */
                LISA_LOGI(TAG, "tuner input full, inflight=%u, cache=%u",
                          g_tunner_audio.inflight_count,
                          (uint32_t)xStreamBufferBytesAvailable(g_tunner_audio.pcm_cache));
                break;
            }
            if (ret != 0) {
                LISA_LOGW(TAG, "async tuner process failed, fallback direct play");
                (void)tunner_audio_output_write_direct(g_tunner_pending, submit_len);
            }

            if (g_tunner_audio.pending_len > submit_len) {
                memmove(g_tunner_pending,
                        &g_tunner_pending[submit_len],
                        g_tunner_audio.pending_len - submit_len);
            }
            g_tunner_audio.pending_len -= submit_len;
            worked = true;
        }

        if (!g_tunner_audio.bypass_active &&
            g_tunner_audio.last_rx_tick != 0U &&
            tunner_audio_should_bypass_stall(
                g_tunner_audio.inflight_count > 0U,
                g_tunner_audio.rx_started,
                g_tunner_audio.output_pending_len > 0U,
                (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount() - g_tunner_audio.last_rx_tick),
                tunner_audio_stall_timeout_ms())) {
            LISA_LOGW(TAG,
                      "tuner rx stalled, bypass current session, direct=%d inflight=%u elapsed=%u",
                      g_tunner_audio.direct_mode,
                      g_tunner_audio.inflight_count,
                      (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount() - g_tunner_audio.last_rx_tick));
            tunner_audio_stop_tuner_only();
            g_tunner_audio.last_rx_tick = 0;
            g_tunner_audio.rx_started = false;
            g_tunner_audio.stop_requested = false;
            tunner_audio_inflight_reset();
            g_tunner_audio.bypass_active = true;
            tunner_audio_play_pending_direct();
            worked = true;
        }

        if (g_tunner_audio.stop_requested) {
            int stop_ret = tunner_audio_stop_session(false, true);

            xSemaphoreGive(g_tunner_audio.lock);
            if (stop_ret != 0) {
                vTaskDelay(pdMS_TO_TICKS(TUNNER_STOP_RETRY_DELAY_MS));
            }
            continue;
        } else if (xStreamBufferBytesAvailable(g_tunner_audio.pcm_cache) == 0 &&
                   g_tunner_audio.pending_len > 0) {
            int ret = tunner_audio_flush_pending_locked();
            if (ret > 0) {
                /* wait for some rx to drain before retrying the tail frame */
            } else if (ret != 0) {
                LISA_LOGW(TAG, "flush pending frame through tuner failed: %d", ret);
            } else {
                worked = true;
            }
        }

        drain_ret = tunner_audio_drain_available();
        if (drain_ret < 0) {
            LISA_LOGW(TAG, "drain processed pcm failed: %d", drain_ret);
        } else if (drain_ret > 0) {
            worked = true;
        }

        if (!worked) {
            xSemaphoreGive(g_tunner_audio.lock);
            if (g_tunner_audio.stop_requested) {
                vTaskDelay(pdMS_TO_TICKS(TUNNER_STOP_RETRY_DELAY_MS));
            } else if (g_tunner_audio.rx_sem != NULL) {
                (void)xSemaphoreTake(g_tunner_audio.rx_sem, pdMS_TO_TICKS(TUNNER_TASK_WAIT_MS));
            } else {
                vTaskDelay(pdMS_TO_TICKS(TUNNER_TASK_WAIT_MS));
            }
        } else {
            xSemaphoreGive(g_tunner_audio.lock);
            taskYIELD();
        }
    }

    g_tunner_audio.task = NULL;
    vTaskDelete(NULL);
}

int tunner_audio_play_init(void)
{
    if (g_tunner_audio.lock == NULL) {
        g_tunner_audio.lock = xSemaphoreCreateMutex();
        if (g_tunner_audio.lock == NULL) {
            LISA_LOGE(TAG, "create lock failed");
            return -1;
        }
    }

    if (g_tunner_audio.pcm_cache == NULL) {
        g_tunner_audio.pcm_cache = xStreamBufferCreateStatic(sizeof(g_tunner_pcm_cache), 1,
                                                             g_tunner_pcm_cache,
                                                             &g_tunner_audio.pcm_cache_struct);
        if (g_tunner_audio.pcm_cache == NULL) {
            LISA_LOGE(TAG, "create pcm cache failed");
            return -1;
        }
    }

    if (g_tunner_audio.task == NULL) {
        g_tunner_audio.running = true;
        if (xTaskCreate(tunner_audio_task, "tunner_play",
                        TUNNER_TASK_STACK_SIZE, NULL,
                        TUNNER_TASK_PRIORITY,
                        &g_tunner_audio.task) != pdPASS) {
            g_tunner_audio.running = false;
            g_tunner_audio.task = NULL;
            LISA_LOGE(TAG, "create tunner task failed");
            return -1;
        }
    }

    return 0;
}

int tunner_audio_play_set_param(const void *param, uint32_t len)
{
    int ret;

    if (param == NULL || len == 0 || len > sizeof(g_tunner_param_override)) {
        return -1;
    }

    ret = tunner_audio_play_init();
    if (ret != 0) {
        return ret;
    }

    if (xSemaphoreTake(g_tunner_audio.lock, portMAX_DELAY) != pdPASS) {
        return -1;
    }

    if (g_tunner_audio.tuner_inited) {
        ret = acomp_tuner_set_param((void *)param, len);
    } else {
        ret = 0;
    }

    if (ret == 0) {
        memcpy(g_tunner_param_override, param, len);
        g_tunner_audio.param_override_len = len;
        g_tunner_audio.param_override_valid = true;
        LISA_LOGI(TAG, "EQ parameter override committed: len=%u live=%u",
                  len, g_tunner_audio.tuner_inited ? 1U : 0U);
    } else {
        LISA_LOGE(TAG, "EQ parameter override rejected: len=%u ret=%d; cache unchanged",
                  len, ret);
    }

    xSemaphoreGive(g_tunner_audio.lock);
    return ret;
}

uint32_t tunner_audio_play_get_sample_rate(void)
{
    uint32_t sample_rate;

    if (g_tunner_audio.tuner_sample_rate != 0) {
        sample_rate = g_tunner_audio.tuner_sample_rate;
    } else if (g_tunner_audio.audio_sample_rate != 0) {
        sample_rate = g_tunner_audio.audio_sample_rate;
    } else {
        sample_rate = 16000;
    }

    return sample_rate;
}

int tunner_audio_play_prepare(uint32_t sample_rate)
{
    int ret;

    ret = tunner_audio_play_init();
    if (ret != 0) {
        return ret;
    }

    if (xSemaphoreTake(g_tunner_audio.lock, portMAX_DELAY) != pdPASS) {
        return -1;
    }

    if (g_tunner_audio.stop_requested) {
        ret = tunner_audio_stop_session(false, true);
        if (ret != 0) {
            xSemaphoreGive(g_tunner_audio.lock);
            return ret;
        }
    }

    ret = tunner_audio_output_prepare(sample_rate);
    if (ret == 0) {
        ret = tunner_audio_prepare_tuner(sample_rate);
    }
    if (ret != 0) {
        xSemaphoreGive(g_tunner_audio.lock);
        return ret;
    }

    tunner_audio_session_reset_locked();
    g_tunner_audio.direct_mode = false;
    g_tunner_audio.last_rx_tick = xTaskGetTickCount();
    LISA_LOGI(TAG, "playback session prepared: rate=%u mode=async", sample_rate);
    xSemaphoreGive(g_tunner_audio.lock);
    return 0;
}

int tunner_audio_direct_prepare(uint32_t sample_rate)
{
    int ret = tunner_audio_play_prepare(sample_rate);

    if (ret != 0) {
        return ret;
    }

    if (g_tunner_audio.lock == NULL) {
        return -1;
    }

    if (xSemaphoreTake(g_tunner_audio.lock, portMAX_DELAY) != pdPASS) {
        return -1;
    }

    g_tunner_audio.direct_mode = true;
    LISA_LOGI(TAG, "playback session mode=direct rate=%u", sample_rate);
    xSemaphoreGive(g_tunner_audio.lock);
    return 0;
}

int tunner_audio_direct_write(const void *data, uint32_t len, uint32_t sample_rate)
{
    uint32_t written;

    if (data == NULL || len == 0U) {
        return -1;
    }

    if ((len & 0x1U) != 0U) {
        len -= 1U;
        if (len == 0U) {
            return 0;
        }
        LISA_LOGW(TAG, "trim odd pcm tail byte");
    }

    if (g_tunner_audio.stop_requested) {
        int ret = tunner_audio_direct_prepare(sample_rate);

        if (ret != 0) {
            return ret;
        }
    }

    if (g_tunner_audio.bypass_active) {
        return (tunner_audio_output_write_direct(data, len) < 0) ? -1 : (int)len;
    }

    if (g_tunner_audio.stop_requested ||
        !g_tunner_audio.audio_started || !g_tunner_audio.tuner_inited ||
        g_tunner_audio.audio_sample_rate != sample_rate ||
        g_tunner_audio.tuner_sample_rate != sample_rate) {
        int ret = tunner_audio_direct_prepare(sample_rate);
        if (ret != 0) {
            if (g_tunner_audio.stop_requested) {
                return ret;
            }
            LISA_LOGW(TAG, "tuner unavailable, fallback to direct play");
            return (tunner_audio_output_write_direct(data, len) < 0) ? -1 : (int)len;
        }
    }

    if (g_tunner_audio.lock == NULL) {
        return -1;
    }

    if (xSemaphoreTake(g_tunner_audio.lock, portMAX_DELAY) != pdPASS) {
        return -1;
    }

    if (g_tunner_audio.stop_requested) {
        int stop_ret = tunner_audio_stop_session(false, true);

        if (stop_ret != 0) {
            xSemaphoreGive(g_tunner_audio.lock);
            return stop_ret;
        }
    }

    if (g_tunner_audio.bypass_active) {
        int ret = tunner_audio_output_write_direct(data, len);
        xSemaphoreGive(g_tunner_audio.lock);
        return (ret < 0) ? -1 : (int)len;
    }

    g_tunner_audio.direct_mode = true;
    if (!g_tunner_audio.trace_input_logged) {
        LISA_LOGI(TAG, "first direct PCM input: bytes=%u rate=%u", len, sample_rate);
        g_tunner_audio.trace_input_logged = true;
    }
    written = tunner_audio_direct_write_locked((const uint8_t *)data, len);
    xSemaphoreGive(g_tunner_audio.lock);

    return (int)written;
}

int tunner_audio_play_write(const void *data, uint32_t len, uint32_t sample_rate)
{
    size_t sent;

    if (data == NULL || len == 0) {
        return -1;
    }

    if ((len & 0x1U) != 0U) {
        len -= 1U;
        if (len == 0U) {
            return 0;
        }
        LISA_LOGW(TAG, "trim odd pcm tail byte");
    }

    if (g_tunner_audio.stop_requested) {
        int ret = tunner_audio_play_prepare(sample_rate);

        if (ret != 0) {
            return ret;
        }
    }

    if (g_tunner_audio.bypass_active) {
        return tunner_audio_output_write_direct(data, len);
    }

    if (g_tunner_audio.stop_requested ||
        !g_tunner_audio.audio_started || !g_tunner_audio.tuner_inited ||
        g_tunner_audio.audio_sample_rate != sample_rate ||
        g_tunner_audio.tuner_sample_rate != sample_rate) {
        int ret = tunner_audio_play_prepare(sample_rate);
        if (ret != 0) {
            if (g_tunner_audio.stop_requested) {
                return ret;
            }
            LISA_LOGW(TAG, "tuner unavailable, fallback to direct play");
            return tunner_audio_output_write_direct(data, len);
        }
    }

    if (g_tunner_audio.pcm_cache == NULL || g_tunner_audio.lock == NULL) {
        return -1;
    }

    g_tunner_audio.direct_mode = false;
    if (!g_tunner_audio.trace_input_logged) {
        LISA_LOGI(TAG, "first async PCM input: bytes=%u rate=%u", len, sample_rate);
        g_tunner_audio.trace_input_logged = true;
    }
    /* Use blocking wait to handle tuner initialization latency */
    sent = xStreamBufferSend(g_tunner_audio.pcm_cache, data, len,
                             pdMS_TO_TICKS(TUNNER_WRITE_TIMEOUT_MS));

    if (sent > 0U && g_tunner_audio.rx_sem != NULL) {
        xSemaphoreGive(g_tunner_audio.rx_sem);
    }

    if (sent != len) {
        LISA_LOGW(TAG, "pcm cache write incomplete, sent=%u len=%u, "
                  "cache_avail=%u inflight=%u pending=%u",
                  (uint32_t)sent, len,
                  (uint32_t)xStreamBufferBytesAvailable(g_tunner_audio.pcm_cache),
                  g_tunner_audio.inflight_count,
                  g_tunner_audio.pending_len);
        return (sent > 0U) ? 0 : -1;
    }

    return 0;
}

void tunner_audio_play_pcm_output(char *data, int size)
{
    if (data == NULL || size <= 0) {
        return;
    }

    if (tunner_audio_play_prepare(16000U) != 0) {
        return;
    }

    (void)tunner_audio_play_write(data, (uint32_t)size, 16000U);
}

int tunner_audio_play_drain(uint32_t timeout_ms)
{
    uint32_t elapsed_ms = 0;
    const uint32_t check_interval_ms = 10;

    if (g_tunner_audio.pcm_cache == NULL || g_tunner_audio.lock == NULL) {
        return -1;
    }

    while (elapsed_ms < timeout_ms) {
        bool cache_empty = false;
        bool inflight_empty = false;

        if (xSemaphoreTake(g_tunner_audio.lock, pdMS_TO_TICKS(check_interval_ms)) == pdPASS) {
            if (g_tunner_audio.direct_pending_len > 0U) {
                (void)tunner_audio_flush_direct_pending_locked();
            }
            if (g_tunner_audio.output_pending_len > 0U) {
                (void)tunner_audio_output_flush_locked(true, true);
            }
            cache_empty = (xStreamBufferBytesAvailable(g_tunner_audio.pcm_cache) == 0);
            if (g_tunner_audio.direct_pending_len > 0U) {
                cache_empty = false;
            }
            if (g_tunner_audio.output_pending_len > 0U) {
                cache_empty = false;
            }
            inflight_empty = (g_tunner_audio.inflight_count == 0);
            xSemaphoreGive(g_tunner_audio.lock);
        } else {
            /* Cannot get lock, tuner task is busy processing, wait a bit more */
            cache_empty = false;
        }

        if (cache_empty && inflight_empty) {
            /* Give audio device some time to finish buffered playback */
            vTaskDelay(pdMS_TO_TICKS(50));
            return 0;
        }

        vTaskDelay(pdMS_TO_TICKS(check_interval_ms));
        elapsed_ms += check_interval_ms;
    }

    LISA_LOGW(TAG, "drain timeout, cache=%u inflight=%u",
              (uint32_t)xStreamBufferBytesAvailable(g_tunner_audio.pcm_cache),
              g_tunner_audio.inflight_count);
    return -1;
}

int tunner_audio_play_stop(void)
{
    if (g_tunner_audio.lock == NULL || g_tunner_audio.pcm_cache == NULL) {
        return 0;
    }

    if (xSemaphoreTake(g_tunner_audio.lock, pdMS_TO_TICKS(TUNNER_TASK_WAIT_MS)) != pdPASS) {
        g_tunner_audio.stop_requested = true;
        if (g_tunner_audio.rx_sem != NULL) {
            xSemaphoreGive(g_tunner_audio.rx_sem);
        }
        LISA_LOGW(TAG, "stop set without lock");
        return -1;
    }

    g_tunner_audio.stop_requested = true;
    if (g_tunner_audio.rx_sem != NULL) {
        xSemaphoreGive(g_tunner_audio.rx_sem);
    }
    xSemaphoreGive(g_tunner_audio.lock);
    return 0;
}

int tunner_audio_play_stop_sync(void)
{
    if (g_tunner_audio.lock == NULL || g_tunner_audio.pcm_cache == NULL) {
        return 0;
    }

    if (xSemaphoreTake(g_tunner_audio.lock, portMAX_DELAY) != pdPASS) {
        LISA_LOGE(TAG, "sync stop failed to acquire lock");
        return -1;
    }

    int ret = tunner_audio_stop_session(false, true);
    xSemaphoreGive(g_tunner_audio.lock);
    return ret;
}

int tunner_audio_play_reset_for_seek(uint32_t fade_ms)
{
    int ret = 0;

    if (g_tunner_audio.lock == NULL) {
        return 0;
    }
    if (xSemaphoreTake(g_tunner_audio.lock, portMAX_DELAY) != pdPASS) {
        return -1;
    }

    if (g_tunner_audio.audio_started && g_tunner_audio.audio_dev != NULL) {
        tunner_audio_ramp_gain_locked(TUNNER_OUTPUT_DIGITAL_GAIN_DB,
                                      TUNNER_OUTPUT_MUTE_GAIN_DB,
                                      fade_ms, "fade-out");

        ret = lisa_audio_play_stop(g_tunner_audio.audio_dev);
        if (ret != LISA_DEVICE_OK) {
            LISA_LOGE(TAG, "seek reset audio stop failed: %d", ret);
            xSemaphoreGive(g_tunner_audio.lock);
            return ret;
        }
        g_tunner_audio.audio_started = false;
        g_tunner_audio.audio_sample_rate = 0U;
    }

    tunner_audio_abort_session();
    g_tunner_audio.direct_mode = false;
    g_tunner_audio.seek_fade_in_pending = fade_ms > 0U;
    g_tunner_audio.seek_fade_in_ms = fade_ms;
    xSemaphoreGive(g_tunner_audio.lock);
    return 0;
}

void tunner_audio_play_deinit(void)
{
    /* Stop audio while the worker and its mutex are still alive. The worker
     * must not be allowed to exit before the shared audio device is stopped. */
    if (g_tunner_audio.lock != NULL && g_tunner_audio.pcm_cache != NULL) {
        int stop_ret = tunner_audio_play_stop_sync();
        if (stop_ret != 0) {
            LISA_LOGE(TAG, "sync stop during deinit failed: %d", stop_ret);
        }
    }

    if (g_tunner_audio.running) {
        g_tunner_audio.running = false;
        if (g_tunner_audio.rx_sem != NULL) {
            xSemaphoreGive(g_tunner_audio.rx_sem);
        }
    }

    if (g_tunner_audio.task != NULL) {
        uint32_t wait_ms = 0;
        while (g_tunner_audio.task != NULL && wait_ms < TUNNER_TASK_STOP_WAIT_MS) {
            vTaskDelay(pdMS_TO_TICKS(TUNNER_TASK_WAIT_MS));
            wait_ms += TUNNER_TASK_WAIT_MS;
        }

        if (g_tunner_audio.task != NULL) {
            LISA_LOGE(TAG, "tunner task stop timeout after %u ms", wait_ms);
        }
    }

    /* Retry after the worker exits if the dispatcher was still recovering. */
    if (g_tunner_audio.lock != NULL && g_tunner_audio.audio_started) {
        if (xSemaphoreTake(g_tunner_audio.lock, portMAX_DELAY) == pdPASS) {
            int stop_ret = tunner_audio_stop_audio_output();
            if (stop_ret != 0) {
                LISA_LOGE(TAG, "final audio stop during deinit failed: %d",
                          stop_ret);
            }
            xSemaphoreGive(g_tunner_audio.lock);
        }
    }

    if (g_tunner_audio.tuner_started) {
        acomp_tuner_enable(0);
        acomp_tuner_stop();
        g_tunner_audio.tuner_started = false;
    }

    if (g_tunner_audio.tuner_inited) {
        acomp_tuner_enable(0);
        tunner_audio_destroy_streams();
        acomp_tuner_remove_callback(tunner_audio_event_callback);
        acomp_tuner_cleanup();
        g_tunner_audio.tuner_inited = false;
    }

    if (g_tunner_audio.rx_sem != NULL) {
        vSemaphoreDelete(g_tunner_audio.rx_sem);
        g_tunner_audio.rx_sem = NULL;
    }

    if (g_tunner_audio.lock != NULL) {
        vSemaphoreDelete(g_tunner_audio.lock);
        g_tunner_audio.lock = NULL;
    }

    g_tunner_audio.pcm_cache = NULL;
    g_tunner_audio.audio_dev = NULL;
    g_tunner_audio.audio_sample_rate = 0;
    g_tunner_audio.tuner_sample_rate = 0;
    g_tunner_audio.pending_len = 0;
    g_tunner_audio.direct_pending_len = 0;
    g_tunner_audio.output_pending_len = 0;
    g_tunner_audio.seek_fade_in_pending = false;
    g_tunner_audio.seek_fade_in_ms = 0U;
    tunner_audio_inflight_reset();
    g_tunner_audio.bypass_active = false;
    g_tunner_audio.rx_started = false;
    g_tunner_audio.output_started = false;
    g_tunner_audio.last_rx_tick = 0;
    g_tunner_audio.stop_requested = false;
    g_tunner_audio.running = false;
}
