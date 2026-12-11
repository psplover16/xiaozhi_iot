/**
 * @file sgp41_algo.c
 * @brief Lightweight Fixed-Cadence (1 Hz) Gas Index Algorithm for SGP41 VOC & NOx.
 *
 * Converts compensated SRAW_VOC and SRAW_NOX ticks into normalized 1..500 indices (clamp [1,500]; invalid is reported
 * by callers as 0xFFFF, never as an index value)
 * (VOC clean-air baseline = 100, NOx clean-air baseline = 1) with < 200B RAM usage.
 */

#include "sgp41.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define SGP41_CONDITIONING_SEC      10U
#define SGP41_WARMUP_BLACKOUT_SEC   45U
#define SGP41_INDEX_MIN             1
#define SGP41_INDEX_MAX             500

/* 1 Hz adaptive baseline & sigmoid parameters */
#define VOC_ALPHA_MEAN_WARMUP       0.12f
#define VOC_ALPHA_MEAN_TRACK        (1.0f / 43200.0f) /* ~12h time constant */
#define VOC_ALPHA_MEAN_CLEAN        (1.0f / 1800.0f)  /* faster recovery toward cleaner air */
#define VOC_ALPHA_STD               (1.0f / 3600.0f)
#define VOC_STD_MIN                 60.0f
#define VOC_SIGMOID_GAIN            0.65f
#define VOC_LPF_ALPHA               0.35f

#define NOX_ALPHA_MEAN_WARMUP       0.12f
#define NOX_ALPHA_MEAN_TRACK        (1.0f / 43200.0f)
#define NOX_ALPHA_MEAN_CLEAN        (1.0f / 1800.0f)
#define NOX_ALPHA_STD               (1.0f / 3600.0f)
#define NOX_STD_MIN                 30.0f
#define NOX_SIGMOID_GAIN            0.75f
#define NOX_Z_TRIGGER_OFFSET        2.5f
#define NOX_LPF_ALPHA               0.30f

typedef struct {
    bool  initialized;
    float mean;
    float variance;
    float smoothed_index;
} gas_channel_state_t;

typedef struct {
    uint32_t sample_count;
    gas_channel_state_t voc;
    gas_channel_state_t nox;
} sgp41_algo_ctx_t;

static sgp41_algo_ctx_t s_algo = {0};

static int32_t clamp_index(float val)
{
    if (val < (float)SGP41_INDEX_MIN) {
        return SGP41_INDEX_MIN;
    }
    if (val > (float)SGP41_INDEX_MAX) {
        return SGP41_INDEX_MAX;
    }
    return (int32_t)(val + 0.5f);
}

static void update_baseline_stats(gas_channel_state_t *ch, float sraw, float std_min,
                                  bool in_warmup, float alpha_track, float alpha_clean)
{
    if (!ch->initialized) {
        ch->mean = sraw;
        ch->variance = std_min * std_min;
        ch->initialized = true;
        return;
    }

    float delta = sraw - ch->mean;
    float alpha = in_warmup ? VOC_ALPHA_MEAN_WARMUP : ((delta < 0.0f) ? alpha_clean : alpha_track);

    /* Gate upward baseline adaptation during high gas events */
    if (!in_warmup && (ch->smoothed_index > 130.0f) && (delta > 0.0f)) {
        alpha *= 0.1f;
    }

    ch->mean += alpha * delta;

    float sq_err = delta * delta;
    float var_alpha = in_warmup ? 0.10f : VOC_ALPHA_STD;
    ch->variance += var_alpha * (sq_err - ch->variance);
    float min_var = std_min * std_min;
    if (ch->variance < min_var) {
        ch->variance = min_var;
    }
}

static int32_t process_voc_sample(uint16_t sraw_voc, bool in_warmup)
{
    gas_channel_state_t *ch = &s_algo.voc;
    update_baseline_stats(ch, (float)sraw_voc, VOC_STD_MIN, in_warmup,
                          VOC_ALPHA_MEAN_TRACK, VOC_ALPHA_MEAN_CLEAN);

    if (in_warmup) {
        ch->smoothed_index = (float)SGP41_VOC_INDEX_BASELINE;
        return SGP41_VOC_INDEX_BASELINE;
    }

    float std_dev = sqrtf(ch->variance);
    float z = ((float)sraw_voc - ch->mean) / std_dev;
    /* Logistic mapping centered at z=0 -> 100, approaching 500 on elevated VOC */
    float exp_arg = -VOC_SIGMOID_GAIN * z;
    if (exp_arg > 20.0f) {
        exp_arg = 20.0f;
    } else if (exp_arg < -20.0f) {
        exp_arg = -20.0f;
    }
    float raw_index = 500.0f / (1.0f + 4.0f * expf(exp_arg));

    ch->smoothed_index += VOC_LPF_ALPHA * (raw_index - ch->smoothed_index);
    return clamp_index(ch->smoothed_index);
}

static int32_t process_nox_sample(uint16_t sraw_nox, bool conditioning_only, bool in_warmup)
{
    gas_channel_state_t *ch = &s_algo.nox;
    if (conditioning_only) {
        ch->smoothed_index = (float)SGP41_NOX_INDEX_BASELINE;
        return SGP41_NOX_INDEX_BASELINE;
    }

    update_baseline_stats(ch, (float)sraw_nox, NOX_STD_MIN, in_warmup,
                          NOX_ALPHA_MEAN_TRACK, NOX_ALPHA_MEAN_CLEAN);

    if (in_warmup) {
        ch->smoothed_index = (float)SGP41_NOX_INDEX_BASELINE;
        return SGP41_NOX_INDEX_BASELINE;
    }

    float std_dev = sqrtf(ch->variance);
    float z = ((float)sraw_nox - ch->mean) / std_dev;
    float raw_index = (float)SGP41_NOX_INDEX_BASELINE;
    if (z > 0.0f) {
        float exp_arg = -NOX_SIGMOID_GAIN * (z - NOX_Z_TRIGGER_OFFSET);
        if (exp_arg > 20.0f) {
            exp_arg = 20.0f;
        } else if (exp_arg < -20.0f) {
            exp_arg = -20.0f;
        }
        raw_index = 1.0f + (499.0f / (1.0f + expf(exp_arg)));
    }

    ch->smoothed_index += NOX_LPF_ALPHA * (raw_index - ch->smoothed_index);
    return clamp_index(ch->smoothed_index);
}

void sgp41_algo_init(void)
{
    memset(&s_algo, 0, sizeof(s_algo));
    s_algo.voc.smoothed_index = (float)SGP41_VOC_INDEX_BASELINE;
    s_algo.nox.smoothed_index = (float)SGP41_NOX_INDEX_BASELINE;
}

esp_err_t sgp41_algo_process_raw(uint16_t sraw_voc, uint16_t sraw_nox, bool conditioning_only,
                                 int32_t *out_voc_idx, int32_t *out_nox_idx)
{
    if (out_voc_idx == NULL || out_nox_idx == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    s_algo.sample_count++;
    bool in_warmup = (s_algo.sample_count <= SGP41_WARMUP_BLACKOUT_SEC);

    *out_voc_idx = process_voc_sample(sraw_voc, in_warmup);
    *out_nox_idx = process_nox_sample(sraw_nox, conditioning_only, in_warmup);
    return ESP_OK;
}

esp_err_t sgp41_get_indices(float temp_c, float humi_rh, int32_t *out_voc_idx, int32_t *out_nox_idx)
{
    if (out_voc_idx == NULL || out_nox_idx == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_voc_idx = SGP41_VOC_INDEX_BASELINE;
    *out_nox_idx = SGP41_NOX_INDEX_BASELINE;

    uint16_t sraw_voc = SGP41_INVALID_RAW;
    uint16_t sraw_nox = SGP41_INVALID_RAW;
    bool conditioning_only = (s_algo.sample_count < SGP41_CONDITIONING_SEC);

    esp_err_t err;
    if (conditioning_only) {
        err = sgp41_execute_conditioning(temp_c, humi_rh, &sraw_voc);
    } else {
        err = sgp41_measure_raw(temp_c, humi_rh, &sraw_voc, &sraw_nox);
    }

    if (err != ESP_OK) {
        return err;
    }

    return sgp41_algo_process_raw(sraw_voc, sraw_nox, conditioning_only, out_voc_idx, out_nox_idx);
}
