/**
 * @file system_types.c
 * @brief Shared system type helpers (thread-safe sensor cache snapshot, config defaults).
 */

#include <stdio.h>
#include <string.h>
#include "esp_rom_crc.h"
#include "system_types.h"

void sensor_cache_copy_snapshot(const sensor_live_cache_t *src, sensor_live_cache_t *dst)
{
    if (src == NULL || dst == NULL) {
        return;
    }

    if (src->cache_mutex != NULL) {
        if (xSemaphoreTake(src->cache_mutex, pdMS_TO_TICKS(SENSOR_CACHE_MUTEX_TIMEOUT_MS)) != pdTRUE) {
            // Retain previous dst snapshot on mutex timeout so UI refresh does not drop frames.
            return;
        }
        *dst = *src;
        dst->cache_mutex = NULL;
        xSemaphoreGive(src->cache_mutex);
        return;
    }

    *dst = *src;
    dst->cache_mutex = NULL;
}

void sys_config_load_defaults(sys_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }

    memset(cfg, 0, sizeof(sys_config_t));
    cfg->magic              = SYS_CONFIG_MAGIC;
    snprintf(cfg->ntp_server, sizeof(cfg->ntp_server), "%s", SYS_CONFIG_DEFAULT_NTP);
    cfg->timezone_offset    = SYS_CONFIG_DEFAULT_TZ;
    cfg->sht41_interval_sec = SYS_CONFIG_DEFAULT_SHT41_SEC;
    cfg->sgp41_interval_sec = SYS_CONFIG_DEFAULT_SGP41_SEC;
    cfg->gy30_interval_sec  = SYS_CONFIG_DEFAULT_GY30_SEC;
    cfg->log_interval_sec   = SYS_CONFIG_DEFAULT_LOG_SEC;
    cfg->eeprom_warn_pct    = SYS_CONFIG_DEFAULT_EEPROM_WARN_PCT;
    cfg->sd_sync_action     = (uint8_t)SD_SYNC_ACTION_KEEP;
    cfg->system_volume      = SYS_CONFIG_DEFAULT_VOLUME;
    cfg->record_max_minutes = SYS_CONFIG_DEFAULT_REC_MAX_MIN;
    cfg->auto_dimming_en    = 1U;
    cfg->cloud_enabled      = 1U;

    // 相容舊版預設欄位（將於 Phase 2/5 重構後移除）
    cfg->sample_interval_sec = SYS_CONFIG_DEFAULT_SHT41_SEC;
    cfg->psram_window_hours  = 24U;
    cfg->sd_warn_free_mb     = 100U;
    cfg->record_count        = 0U;

    cfg->crc32 = esp_rom_crc32_le(0U, (const uint8_t *)cfg,
                                  (uint32_t)offsetof(sys_config_t, crc32));
}
