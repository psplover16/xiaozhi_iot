#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "system_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file sensor_snapshot.h
 * @brief T-01-06 archive snapshot packer (pure logic, host-testable).
 *
 * The caller (sensor_hub) must hold cache_mutex across
 * sensor_snapshot_note_sgp41() / sensor_snapshot_build() and any
 * seq_state_* access on state->seq, so that reading the live cache,
 * allocating seq_id and resetting the window peaks are one atomic
 * step: two concurrent snapshots can neither reuse a seq nor have
 * their peak windows / seq order swapped.
 *
 * Peak semantics:
 *  - Only valid (non-warmup, successful) SGP41 samples raise the peak.
 *  - peak_valid records whether the window saw such a sample (or was
 *    seeded by a valid current value at reset); a peak of 0 alone is
 *    ambiguous, hence the explicit flag.
 *  - Build resets the peak to the current value when SGP41 is
 *    currently valid (that sample seeds the next window), otherwise
 *    clears it (peak=0, peak_valid=false). It never seeds from an
 *    invalid/warmup/stale current value (e.g. 0xFFFF), which would
 *    otherwise pin every later peak_voc at 0xFFFF.
 *  - If SGP41 failed after valid samples in the window, the captured
 *    peak_voc is still reported while voc/nox are INVALID and
 *    REC_FLAG_SGP41_VALID is clear (flag = current validity).
 *  - With no valid sample in the window, peak_voc = INVALID_VOC_VALUE.
 */

/* Timestamps below this (2024-01-01 UTC) are treated as unsynced:
 * stored as 0 with REC_FLAG_RTC_SYNCED clear. */
#define SENSOR_SNAPSHOT_VALID_EPOCH_MIN 1704067200U

typedef struct {
    seq_state_t seq;      /* G-02 seq_id/seq_epoch allocation state */
    uint16_t    peak_voc; /* window peak, valid only if peak_valid */
    uint16_t    peak_nox;
    bool        peak_valid;
} sensor_snapshot_state_t;

/* Zero peaks; seq is left uninitialized (first build starts 0/0
 * unless boot continuation seeded it first). */
void sensor_snapshot_state_init(sensor_snapshot_state_t *state);
/* Clear window peaks only; seq continuation is preserved. */
void sensor_snapshot_reset_peaks(sensor_snapshot_state_t *state);

/* Note one SGP41 sample. Invalid/warmup samples (valid=false) and
 * INVALID_* values never raise the peak. Values clamp to 0..500. */
void sensor_snapshot_note_sgp41(sensor_snapshot_state_t *state,
                                uint16_t voc, uint16_t nox, bool valid);

/* x10 conversion: round half away from zero, clamp to the SHT41
 * operating range (temp -40..125 C, humi 0..100 %RH). Non-finite
 * input returns the INVALID_* marker and sets *ok=false (ok may be
 * NULL). */
int16_t  sensor_snapshot_temp_x10(float temp_c, bool *ok);
uint16_t sensor_snapshot_humi_x10(float humi_rh, bool *ok);

/**
 * Pack one 32-byte archive record from the live cache.
 * rtc_synced means the system clock is believed synced (DS3231 or
 * NTP); the epoch floor above is still enforced here.
 * On false (NULL argument) nothing is mutated: no seq is consumed
 * and the peak window is not reset.
 */
bool sensor_snapshot_build(sensor_snapshot_state_t *state,
                           const sensor_live_cache_t *cache,
                           uint32_t timestamp, bool rtc_synced,
                           sensor_record_t *out);

#ifdef __cplusplus
}
#endif
