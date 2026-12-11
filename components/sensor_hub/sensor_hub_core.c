/**
 * @file sensor_hub_core.c
 * @brief T-01-07 pure sampling-hub logic: see sensor_hub_core.h.
 *        The only external constants are the SGP41 compensation
 *        defaults from sgp41.h, shared with the real driver.
 */
#include "sensor_hub_core.h"

#include <stddef.h>
#include <string.h>
#include "sgp41.h"

static uint16_t or_default(uint16_t v, uint16_t dflt)
{
    return v ? v : dflt;
}

void sensor_hub_core_set_intervals(sensor_hub_core_t *core, uint16_t sht_sec,
                                   uint16_t gy_sec, uint16_t log_sec)
{
    if (core == NULL) return;
    core->sht_sec = or_default(sht_sec, SYS_CONFIG_DEFAULT_SHT41_SEC);
    core->gy_sec = or_default(gy_sec, SYS_CONFIG_DEFAULT_GY30_SEC);
    core->log_sec = or_default(log_sec, SYS_CONFIG_DEFAULT_LOG_SEC);
}

void sensor_hub_core_init(sensor_hub_core_t *core, uint16_t sht_sec,
                          uint16_t gy_sec, uint16_t log_sec)
{
    if (core == NULL) return;
    seq_state_t seq = core->snap.seq; /* preserve boot continuation */
    SemaphoreHandle_t mutex = core->cache.cache_mutex; /* hub-owned */
    memset(core, 0, sizeof(*core));
    core->snap.seq = seq;
    core->cache.cache_mutex = mutex;
    core->cache.current_voc = INVALID_VOC_VALUE;
    core->cache.current_nox = INVALID_NOX_VALUE;
    sensor_snapshot_reset_peaks(&core->snap);
    sensor_hub_core_set_intervals(core, sht_sec, gy_sec, log_sec);
}

uint32_t sensor_hub_schedule(uint32_t tick, uint16_t sht_sec,
                             uint16_t gy_sec, uint16_t log_sec)
{
    sht_sec = or_default(sht_sec, SYS_CONFIG_DEFAULT_SHT41_SEC);
    gy_sec = or_default(gy_sec, SYS_CONFIG_DEFAULT_GY30_SEC);
    log_sec = or_default(log_sec, SYS_CONFIG_DEFAULT_LOG_SEC);
    uint32_t due = SENSOR_HUB_DUE_SGP41; /* fixed 1 s, never configured */
    if (tick % sht_sec == 0U) due |= SENSOR_HUB_DUE_SHT41;
    if (tick % gy_sec == 0U) due |= SENSOR_HUB_DUE_GY30;
    if ((tick + 1U) % log_sec == 0U) due |= SENSOR_HUB_DUE_LOG;
    return due;
}

void sensor_hub_core_compensation(const sensor_hub_core_t *core,
                                  float *out_temp_c, float *out_humi_rh)
{
    float t = SGP41_DEFAULT_COMP_TEMP_C, h = SGP41_DEFAULT_COMP_HUMI_RH;
    if (core != NULL &&
        (core->cache.sensor_status_mask & SENSOR_STATUS_SHT41_VALID)) {
        t = core->cache.current_temp;
        h = core->cache.current_humi;
    }
    if (out_temp_c != NULL) *out_temp_c = t;
    if (out_humi_rh != NULL) *out_humi_rh = h;
}

void sensor_hub_core_apply_sht41(sensor_hub_core_t *core, bool ok,
                                 float temp_c, float humi_rh, uint32_t now)
{
    if (core == NULL) return;
    if (ok) {
        core->cache.current_temp = temp_c;
        core->cache.current_humi = humi_rh;
        core->cache.last_update_sht41 = now;
        core->cache.sensor_status_mask |= SENSOR_STATUS_SHT41_VALID;
    } else { /* keep last value, clear validity only */
        core->cache.sensor_status_mask &= (uint16_t)~SENSOR_STATUS_SHT41_VALID;
    }
}

void sensor_hub_core_apply_gy30(sensor_hub_core_t *core, bool ok,
                                uint16_t lux, uint32_t now)
{
    if (core == NULL) return;
    if (ok) {
        core->cache.current_lux = lux;
        core->cache.last_update_gy30 = now;
        core->cache.sensor_status_mask |= SENSOR_STATUS_GY30_VALID;
    } else {
        core->cache.sensor_status_mask &= (uint16_t)~SENSOR_STATUS_GY30_VALID;
    }
}

static uint16_t clamp_index(int32_t v)
{
    return (uint16_t)((v < 0) ? 0 : ((v > 500) ? 500 : v));
}

void sensor_hub_core_apply_sgp41(sensor_hub_core_t *core, bool ok,
                                 int32_t voc, int32_t nox, uint32_t now)
{
    if (core == NULL) return;
    core->sgp_ticks++;
    bool warmup = (core->sgp_ticks <= SENSOR_HUB_SGP41_WARMUP_SEC);
    uint16_t mask = core->cache.sensor_status_mask;
    mask &= (uint16_t)~(SENSOR_STATUS_SGP41_VALID | SENSOR_STATUS_SGP41_WARMUP);
    if (ok) {
        uint16_t v = clamp_index(voc), n = clamp_index(nox);
        core->cache.current_voc = v;
        core->cache.current_nox = n;
        /* Warmup values are live-display only: no archive peak. */
        sensor_snapshot_note_sgp41(&core->snap, v, n, !warmup);
        core->cache.window_peak_voc = core->snap.peak_voc;
        core->cache.window_peak_nox = core->snap.peak_nox;
        core->cache.last_update_sgp41 = now;
        mask |= warmup ? SENSOR_STATUS_SGP41_WARMUP : SENSOR_STATUS_SGP41_VALID;
    }
    core->cache.sensor_status_mask = mask;
}

uint32_t sensor_hub_core_tick(sensor_hub_core_t *core,
                              const sensor_hub_drivers_t *drv, uint32_t now)
{
    if (core == NULL || drv == NULL) return 0U;
    uint32_t due = sensor_hub_schedule(core->tick, core->sht_sec,
                                       core->gy_sec, core->log_sec);
    if (due & SENSOR_HUB_DUE_SHT41) {
        float t = 0, h = 0;
        bool ok = drv->read_sht41 != NULL && drv->read_sht41(drv->ctx, &t, &h);
        sensor_hub_core_apply_sht41(core, ok, t, h, now);
    }
    /* SGP41 every tick; compensation uses the SHT41 sample just
     * taken above when due, else the latest valid one. */
    float ct = 0, ch = 0;
    sensor_hub_core_compensation(core, &ct, &ch);
    int32_t voc = 0, nox = 0;
    bool ok = drv->read_sgp41 != NULL &&
              drv->read_sgp41(drv->ctx, ct, ch, &voc, &nox);
    sensor_hub_core_apply_sgp41(core, ok, voc, nox, now);
    if (due & SENSOR_HUB_DUE_GY30) {
        uint16_t lux = 0;
        bool gy_ok = drv->read_gy30 != NULL && drv->read_gy30(drv->ctx, &lux);
        sensor_hub_core_apply_gy30(core, gy_ok, lux, now);
    }
    core->tick++;
    return due;
}

bool sensor_hub_core_build_record(sensor_hub_core_t *core, uint32_t timestamp,
                                  bool rtc_synced, sensor_record_t *out)
{
    if (core == NULL) return false;
    bool ok = sensor_snapshot_build(&core->snap, &core->cache,
                                    timestamp, rtc_synced, out);
    if (ok) {
        core->cache.window_peak_voc = core->snap.peak_voc;
        core->cache.window_peak_nox = core->snap.peak_nox;
    }
    return ok;
}
