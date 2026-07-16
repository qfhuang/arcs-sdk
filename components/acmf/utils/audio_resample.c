/**
 * Copyright (c) 2026, LISTENAI
 *
 * Audio Resample Utility — mono int16_t resampler.
 *
 * Algorithm selection:
 *   - Integer upsampling   (out > in, integer ratio): zero insertion + simple moving average LPF
 *   - Integer downsampling (in > out, integer ratio): simple moving average LPF + decimate
 *   - Non-integer ratio:   linear interpolation with fractional position tracking
 */

#include "audio_resample.h"

#include <string.h>
#include <stddef.h>

#include <lisa_log.h>
#include <lisa_mem.h>

#define TAG "resample"

/* ------------------------------------------------------------------ */
/*  GCD helper                                                         */
/* ------------------------------------------------------------------ */

static uint32_t gcd(uint32_t a, uint32_t b)
{
    while (b) {
        uint32_t t = b;
        b = a % b;
        a = t;
    }
    return a;
}

/* ------------------------------------------------------------------ */
/*  Resampler struct                                                   */
/* ------------------------------------------------------------------ */

struct audio_resampler {
    uint32_t in_rate;
    uint32_t out_rate;
    uint32_t ratio_num;   /* out_rate / gcd */
    uint32_t ratio_den;   /* in_rate  / gcd */
    int      is_integer_ratio; /* 1 if ratio_num == 1 || ratio_den == 1 */

    /* State for moving average LPF (integer path) */
    int32_t  lpf_acc;    /* running accumulator */
    uint32_t lpf_count;  /* number of samples in accumulator */

    /* State for linear interpolation (non-integer path) */
    uint32_t frac_pos;   /* fractional phase: numerator, denominator = ratio_den */
    int16_t  last_sample; /* last input sample seen (for interpolation across chunks) */
};

/* ------------------------------------------------------------------ */
/*  Public API                                                         */
/* ------------------------------------------------------------------ */

audio_resampler_t *audio_resample_create(uint32_t in_rate, uint32_t out_rate)
{
    if (in_rate == 0 || out_rate == 0) {
        LISA_LOGE(TAG, "invalid rates: in=%u out=%u", in_rate, out_rate);
        return NULL;
    }

    audio_resampler_t *rs = (audio_resampler_t *)lisa_mem_alloc(sizeof(audio_resampler_t));
    if (!rs) {
        LISA_LOGE(TAG, "alloc failed");
        return NULL;
    }
    memset(rs, 0, sizeof(*rs));

    uint32_t g = gcd(in_rate, out_rate);
    rs->in_rate    = in_rate;
    rs->out_rate   = out_rate;
    rs->ratio_num  = out_rate / g;  /* upsampling factor */
    rs->ratio_den  = in_rate  / g;  /* downsampling factor */

    rs->is_integer_ratio = (rs->ratio_num == 1 || rs->ratio_den == 1) ? 1 : 0;

    rs->lpf_acc    = 0;
    rs->lpf_count  = 0;
    rs->frac_pos   = 0;
    rs->last_sample = 0;

    LISA_LOGI(TAG, "create: %uHz -> %uHz, num=%u den=%u integer=%d",
              in_rate, out_rate, rs->ratio_num, rs->ratio_den, rs->is_integer_ratio);

    return rs;
}

int audio_resample_get_out_samples(audio_resampler_t *rs, int in_samples)
{
    if (!rs || in_samples <= 0) {
        return 0;
    }
    /* Ceiling division: ceil(in_samples * ratio_num / ratio_den) */
    return (int)(((uint64_t)in_samples * rs->ratio_num + rs->ratio_den - 1) / rs->ratio_den);
}

/**
 * Integer upsampling: sample-and-hold.
 *
 * For each input sample, repeat it `factor` times in the output.
 * This is the simplest correct upsampling — equivalent to zero insertion
 * followed by an ideal box LPF of length `factor`.
 *
 * Produces exactly `in_samples * factor` output samples.
 */
static int resample_upsample(audio_resampler_t *rs,
                             const int16_t *in, int in_samples,
                             int16_t *out, int out_capacity)
{
    uint32_t factor = rs->ratio_num; /* integer upsampling factor */
    int out_idx = 0;

    for (int i = 0; i < in_samples; i++) {
        for (uint32_t k = 0; k < factor; k++) {
            if (out_idx >= out_capacity) {
                return out_idx;
            }
            out[out_idx++] = in[i];
        }
    }
    return out_idx;
}

/**
 * Integer downsampling: simple moving average LPF then decimate.
 *
 * Anti-aliasing LPF: for each input sample we accumulate into a moving average
 * of length 'factor' (= ratio_den). Every 'factor' input samples we emit one
 * output sample (the average), which implements both the LPF and the decimation.
 * State is preserved across chunks.
 */
static int resample_downsample(audio_resampler_t *rs,
                               const int16_t *in, int in_samples,
                               int16_t *out, int out_capacity)
{
    uint32_t factor = rs->ratio_den; /* integer downsampling factor */
    int out_idx = 0;

    for (int i = 0; i < in_samples; i++) {
        rs->lpf_acc += (int32_t)in[i];
        rs->lpf_count++;

        if (rs->lpf_count == factor) {
            if (out_idx >= out_capacity) {
                LISA_LOGE(TAG, "downsample: output buffer full at %d", out_idx);
                /* Reset state so next chunk starts clean */
                rs->lpf_acc   = 0;
                rs->lpf_count = 0;
                return out_idx;
            }
            out[out_idx++] = (int16_t)(rs->lpf_acc / (int32_t)factor);
            rs->lpf_acc    = 0;
            rs->lpf_count  = 0;
        }
    }
    return out_idx;
}

/**
 * Non-integer ratio: linear interpolation.
 *
 * We model the output time axis as advancing by (ratio_den / ratio_num) input
 * samples per output sample. The fractional position `frac_pos` (in units of
 * 1/ratio_num of an input sample) tracks where we are between two input samples.
 * `last_sample` holds the most recent consumed input sample so interpolation
 * works across chunk boundaries.
 *
 * Invariant entering the function:
 *   frac_pos  in [0, ratio_num)          (phase within the current input interval)
 *   last_sample = in[-1] (previous chunk's last input sample)
 */
static int resample_linear(audio_resampler_t *rs,
                           const int16_t *in, int in_samples,
                           int16_t *out, int out_capacity)
{
    uint32_t num = rs->ratio_num; /* output steps per input sample */
    uint32_t den = rs->ratio_den; /* input steps per output sample (conceptually) */
    uint32_t frac = rs->frac_pos;
    int16_t  prev = rs->last_sample;
    int out_idx = 0;
    int in_idx  = 0;

    while (in_idx < in_samples) {
        int16_t cur = in[in_idx];

        /*
         * Emit all output samples that fall within the interval [prev, cur].
         * frac is the fractional phase: 0 => prev, num => cur.
         * Output = prev + (cur - prev) * frac / num.
         */
        while (frac < num) {
            if (out_idx >= out_capacity) {
                LISA_LOGE(TAG, "linear: output buffer full at %d", out_idx);
                rs->frac_pos   = frac;
                rs->last_sample = prev;
                return out_idx;
            }
            int32_t val = (int32_t)prev
                        + ((int32_t)(cur - prev) * (int32_t)frac) / (int32_t)num;
            /* Clamp to int16 range */
            if (val >  32767) val =  32767;
            if (val < -32768) val = -32768;
            out[out_idx++] = (int16_t)val;

            frac += den; /* advance by one output step (= den/num input samples) */
        }

        /* Move to next input sample, carry over fractional remainder */
        frac -= num;
        prev  = cur;
        in_idx++;
    }

    rs->frac_pos    = frac;
    rs->last_sample = prev;
    return out_idx;
}

int audio_resample_process(audio_resampler_t *rs,
                           const int16_t *in, int in_samples,
                           int16_t *out, int out_capacity)
{
    if (!rs || !in || !out) {
        return -1;
    }
    if (in_samples <= 0) {
        return 0;
    }

    /* Passthrough: same rate */
    if (rs->in_rate == rs->out_rate) {
        int n = in_samples < out_capacity ? in_samples : out_capacity;
        memcpy(out, in, (size_t)n * sizeof(int16_t));
        return n;
    }

    if (rs->is_integer_ratio) {
        if (rs->ratio_num > rs->ratio_den) {
            /* Upsample */
            return resample_upsample(rs, in, in_samples, out, out_capacity);
        } else {
            /* Downsample */
            return resample_downsample(rs, in, in_samples, out, out_capacity);
        }
    } else {
        /* Non-integer ratio */
        return resample_linear(rs, in, in_samples, out, out_capacity);
    }
}

void audio_resample_destroy(audio_resampler_t *rs)
{
    if (rs) {
        lisa_mem_free(rs);
    }
}
