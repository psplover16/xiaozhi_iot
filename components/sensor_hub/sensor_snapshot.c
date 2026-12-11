/**
 * @file sensor_snapshot.c
 * @brief T-01-06 archive snapshot packer: see sensor_snapshot.h for
 *        the peak / invalid / timestamp semantics. Pure logic; the
 *        only external helpers are the G-02 seq/CRC32 functions in
 *        board_config (sensor_record_finalize_crc32 computes the
 *        same IEEE CRC32 over the first 28 bytes as
 *        board_calc_crc32()).
 */
#include "sensor_snapshot.h"

#include <math.h>
#include <string.h>

#define SGP41_INDEX_MAX   500U
#define TEMP_X10_MIN      (-400)
#define TEMP_X10_MAX      1250
#define HUMI_X10_MAX      1000U

void sensor_snapshot_state_init(sensor_snapshot_state_t *state)
{
    if (state == NULL) return;
    memset(state, 0, sizeof(*state));
}

void sensor_snapshot_reset_peaks(sensor_snapshot_state_t *state)
{
    if (state == NULL) return;
    state->peak_voc = 0U;
    state->peak_nox = 0U;
    state->peak_valid = false;
}

static uint16_t clamp_index(uint16_t v)
{
    return (v > SGP41_INDEX_MAX) ? (uint16_t)SGP41_INDEX_MAX : v;
}

void sensor_snapshot_note_sgp41(sensor_snapshot_state_t *state,
                                uint16_t voc, uint16_t nox, bool valid)
{
    if (state == NULL || !valid) return;
    if (voc == INVALID_VOC_VALUE || nox == INVALID_NOX_VALUE) return;
    voc = clamp_index(voc);
    nox = clamp_index(nox);
    if (!state->peak_valid || voc > state->peak_voc) state->peak_voc = voc;
    if (!state->peak_valid || nox > state->peak_nox) state->peak_nox = nox;
    state->peak_valid = true;
}

int16_t sensor_snapshot_temp_x10(float temp_c, bool *ok)
{
    if (!isfinite(temp_c)) {
        if (ok != NULL) *ok = false;
        return INVALID_TEMP_VALUE;
    }
    if (ok != NULL) *ok = true;
    float scaled = temp_c * 10.0f;
    if (scaled < (float)TEMP_X10_MIN) scaled = (float)TEMP_X10_MIN;
    if (scaled > (float)TEMP_X10_MAX) scaled = (float)TEMP_X10_MAX;
    /* Round half away from zero (plain cast truncates toward zero). */
    return (int16_t)(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
}

uint16_t sensor_snapshot_humi_x10(float humi_rh, bool *ok)
{
    if (!isfinite(humi_rh)) {
        if (ok != NULL) *ok = false;
        return INVALID_HUMI_VALUE;
    }
    if (ok != NULL) *ok = true;
    float scaled = humi_rh * 10.0f;
    if (scaled < 0.0f) scaled = 0.0f;
    if (scaled > (float)HUMI_X10_MAX) scaled = (float)HUMI_X10_MAX;
    return (uint16_t)(scaled + 0.5f);
}

bool sensor_snapshot_build(sensor_snapshot_state_t *state,
                           const sensor_live_cache_t *cache,
                           uint32_t timestamp, bool rtc_synced,
                           sensor_record_t *out)
{
    if (state == NULL || cache == NULL || out == NULL) return false;

    sensor_record_t rec;
    memset(&rec, 0, sizeof(rec));
    uint16_t mask = cache->sensor_status_mask;

    if (timestamp >= SENSOR_SNAPSHOT_VALID_EPOCH_MIN) {
        rec.timestamp = timestamp;
        if (rtc_synced) rec.status_flags |= REC_FLAG_RTC_SYNCED;
    } /* else unsynced: timestamp 0, no RTC flag */

    bool temp_ok = false, humi_ok = false;
    int16_t temp_x10 = sensor_snapshot_temp_x10(cache->current_temp, &temp_ok);
    uint16_t humi_x10 = sensor_snapshot_humi_x10(cache->current_humi, &humi_ok);
    if ((mask & SENSOR_STATUS_SHT41_VALID) && temp_ok && humi_ok) {
        rec.temperature = temp_x10;
        rec.humidity = humi_x10;
        rec.status_flags |= REC_FLAG_SHT41_VALID;
    } else {
        rec.temperature = INVALID_TEMP_VALUE;
        rec.humidity = INVALID_HUMI_VALUE;
    }

    if (mask & SENSOR_STATUS_GY30_VALID) {
        rec.lux = cache->current_lux;
        rec.status_flags |= REC_FLAG_GY30_VALID;
    } /* else lux 0 (no INVALID_LUX marker; flag distinguishes dark) */

    bool sgp_valid = (mask & SENSOR_STATUS_SGP41_VALID) &&
                     cache->current_voc != INVALID_VOC_VALUE &&
                     cache->current_nox != INVALID_NOX_VALUE;
    uint16_t cur_voc = sgp_valid ? clamp_index(cache->current_voc) : 0U;
    uint16_t cur_nox = sgp_valid ? clamp_index(cache->current_nox) : 0U;
    if (sgp_valid) {
        rec.voc_index = cur_voc;
        rec.nox_index = cur_nox;
        rec.status_flags |= REC_FLAG_SGP41_VALID;
    } else {
        rec.voc_index = INVALID_VOC_VALUE;
        rec.nox_index = INVALID_NOX_VALUE;
    }

    /* Window peak, including the current sample even if it was
     * never noted; INVALID when the window saw no valid sample. */
    if (state->peak_valid || sgp_valid) {
        uint16_t peak = state->peak_valid ? state->peak_voc : 0U;
        if (sgp_valid && cur_voc > peak) peak = cur_voc;
        rec.peak_voc = peak;
    } else {
        rec.peak_voc = INVALID_VOC_VALUE;
    }

    /* Allocate seq before mutating peaks: on failure the window
     * and seq state stay untouched. Caller holds cache_mutex, so
     * snapshot + seq + peak reset below are atomic. */
    uint32_t epoch = 0;
    uint16_t seq = 0;
    if (!seq_state_allocate(&state->seq, &epoch, &seq)) return false;
    rec.seq_id = seq;
    sensor_record_set_epoch(&rec, epoch);

    /* Atomic peak reset: seed next window from a valid current
     * value only; never from invalid/warmup/stale current. */
    if (sgp_valid) {
        state->peak_voc = cur_voc;
        state->peak_nox = cur_nox;
        state->peak_valid = true;
    } else {
        sensor_snapshot_reset_peaks(state);
    }

    sensor_record_finalize_crc32(&rec); /* CRC32 over first 28 bytes */
    *out = rec;
    return true;
}
