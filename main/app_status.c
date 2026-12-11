/**
 * @file app_status.c
 * @brief T-05-05: sys_status_snapshot_t assembly for Web /status and
 *        /api/status (dashboard). Sensor values come from the sensor
 *        hub live cache (1 s SGP41 tick), falling back to the latest
 *        archive record for temp/humi/lux before the cache is ready.
 *        Validity/warmup flags travel with the values so the dashboard
 *        can show "--"/warmup instead of fake-normal numbers.
 *        sync_pending is the EEPROM unsynced count (same判定 as OLED
 *        Sync count and G-03 watermark logic).
 */
#include "app_bridges.h"
#include <string.h>
#include "eeprom_blackbox.h"

esp_err_t app_voice_get_sys_status(sys_status_snapshot_t *out_status,
                                   void *ctx)
{
    (void)ctx;
    if (out_status == NULL) return ESP_ERR_INVALID_ARG;
    memset(out_status, 0, sizeof(sys_status_snapshot_t));

    sensor_live_cache_t live;
    if (sensor_hub_get_live_cache(&live) == ESP_OK) {
        uint16_t mask = live.sensor_status_mask;
        out_status->sht41_valid = (mask & SENSOR_STATUS_SHT41_VALID) != 0;
        out_status->gy30_valid = (mask & SENSOR_STATUS_GY30_VALID) != 0;
        out_status->sgp41_warmup = (mask & SENSOR_STATUS_SGP41_WARMUP) != 0;
        out_status->sgp41_valid =
            (mask & SENSOR_STATUS_SGP41_VALID) != 0 &&
            !out_status->sgp41_warmup &&
            live.current_voc != INVALID_VOC_VALUE &&
            live.current_nox != INVALID_NOX_VALUE;
        if (out_status->sht41_valid) {
            out_status->temp_c = live.current_temp;
            out_status->humi_pct = live.current_humi;
            out_status->sensor_valid = true;
        }
        if (out_status->gy30_valid) {
            out_status->lux = (live.current_lux > 0xFFFFU)
                                  ? 0xFFFFU
                                  : (uint16_t)live.current_lux;
        }
        if (out_status->sgp41_valid) {
            out_status->voc_index = live.current_voc;
            out_status->nox_index = live.current_nox;
        }
    }
    if (!out_status->sensor_valid) {
        /* Cache not ready yet: latest archive record is the best
         * available temp/humi/lux (still flagged via sensor_valid). */
        sensor_record_t rec = {0};
        env_stats_t stats = {0};
        if (app_storage_get_latest_snapshot(&rec, &stats)) {
            out_status->sensor_valid = true;
            out_status->sht41_valid =
                (rec.status_flags & REC_FLAG_SHT41_VALID) != 0;
            out_status->gy30_valid =
                (rec.status_flags & REC_FLAG_GY30_VALID) != 0;
            out_status->temp_c = (rec.temperature != INVALID_TEMP_VALUE)
                                     ? ((float)rec.temperature / 10.0f)
                                     : stats.temp_avg;
            out_status->humi_pct = (rec.humidity != INVALID_HUMI_VALUE)
                                       ? ((float)rec.humidity / 10.0f)
                                       : stats.humi_avg;
            out_status->lux = (rec.lux > 0xFFFFU) ? 0xFFFFU
                                                  : (uint16_t)rec.lux;
            out_status->sensor_ts = rec.timestamp;
        }
    }
    out_status->sgp41_warn = sensor_hub_is_sgp41_warning();
    out_status->sync_pending = eeprom_bb_get_unsynced_count();
    app_voice_fill_audio_status(out_status);
    return ESP_OK;
}
