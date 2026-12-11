/**
 * @file system_types.c
 * @brief Shared helpers: sensor cache snapshot, sys_config v2 defaults,
 *        sanitization, validation and legacy v1 migration (G-01).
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

static uint32_t config_crc(const void *cfg, size_t crc_offset)
{
    return esp_rom_crc32_le(0U, (const uint8_t *)cfg, (uint32_t)crc_offset);
}

static uint16_t clamp_u16(uint16_t v, uint16_t lo, uint16_t hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

void sys_config_sanitize(sys_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    cfg->magic = SYS_CONFIG_MAGIC;
    cfg->config_version = SYS_CONFIG_VERSION;
    cfg->wifi_enabled = cfg->wifi_enabled ? 1U : 0U;
    cfg->cloud_enabled = cfg->cloud_enabled ? 1U : 0U;
    cfg->auto_dimming_en = cfg->auto_dimming_en ? 1U : 0U;
    cfg->sgp41_warn_sound_en = cfg->sgp41_warn_sound_en ? 1U : 0U;
    cfg->wifi_ssid[sizeof(cfg->wifi_ssid) - 1U] = '\0';
    cfg->wifi_pass[sizeof(cfg->wifi_pass) - 1U] = '\0';
    cfg->server_url[sizeof(cfg->server_url) - 1U] = '\0';
    cfg->cloud_token[sizeof(cfg->cloud_token) - 1U] = '\0';
    cfg->ntp_server[sizeof(cfg->ntp_server) - 1U] = '\0';
    if (cfg->ntp_server[0] == '\0') {
        snprintf(cfg->ntp_server, sizeof(cfg->ntp_server), "%s", SYS_CONFIG_DEFAULT_NTP);
    }
    cfg->sht41_interval_sec = clamp_u16(cfg->sht41_interval_sec, 1U, 3600U);
    cfg->sgp41_interval_sec = SYS_CONFIG_DEFAULT_SGP41_SEC; /* 固定 1s */
    cfg->gy30_interval_sec = clamp_u16(cfg->gy30_interval_sec, 1U, 3600U);
    cfg->log_interval_sec = clamp_u16(cfg->log_interval_sec, 1U, 65535U);
    cfg->eeprom_warn_pct = (uint8_t)clamp_u16(cfg->eeprom_warn_pct, 50U, 99U);
    cfg->sd_sync_action = (cfg->sd_sync_action == SD_SYNC_ACTION_DELETE)
                              ? (uint8_t)SD_SYNC_ACTION_DELETE
                              : (uint8_t)SD_SYNC_ACTION_KEEP;
    cfg->system_volume = (uint8_t)clamp_u16(cfg->system_volume, 0U, 100U);
    cfg->record_max_minutes = clamp_u16(cfg->record_max_minutes, 1U, 120U);
    cfg->sgp41_voc_warn = clamp_u16(cfg->sgp41_voc_warn, 1U, 500U);
    cfg->sgp41_nox_warn = clamp_u16(cfg->sgp41_nox_warn, 1U, 500U);
    cfg->sgp41_warn_cooldown_min = clamp_u16(cfg->sgp41_warn_cooldown_min, 0U, 1440U);
    cfg->sd_warn_free_mb = clamp_u16(cfg->sd_warn_free_mb,
                                     SYS_CONFIG_SD_WARN_FREE_MB_MIN,
                                     SYS_CONFIG_SD_WARN_FREE_MB_MAX);
    cfg->sample_interval_sec = cfg->sht41_interval_sec;
    cfg->psram_window_hours = (uint8_t)clamp_u16(cfg->psram_window_hours, 1U, 24U);
    cfg->crc32 = config_crc(cfg, offsetof(sys_config_t, crc32));
}

void sys_config_load_defaults(sys_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    memset(cfg, 0, sizeof(sys_config_t));
    cfg->wifi_enabled = 1U;
    snprintf(cfg->ntp_server, sizeof(cfg->ntp_server), "%s", SYS_CONFIG_DEFAULT_NTP);
    cfg->timezone_offset = SYS_CONFIG_DEFAULT_TZ;
    cfg->sht41_interval_sec = SYS_CONFIG_DEFAULT_SHT41_SEC;
    cfg->sgp41_interval_sec = SYS_CONFIG_DEFAULT_SGP41_SEC;
    cfg->gy30_interval_sec = SYS_CONFIG_DEFAULT_GY30_SEC;
    cfg->log_interval_sec = SYS_CONFIG_DEFAULT_LOG_SEC;
    cfg->eeprom_warn_pct = SYS_CONFIG_DEFAULT_EEPROM_WARN_PCT;
    cfg->sd_sync_action = (uint8_t)SD_SYNC_ACTION_KEEP;
    cfg->system_volume = SYS_CONFIG_DEFAULT_VOLUME;
    cfg->record_max_minutes = SYS_CONFIG_DEFAULT_REC_MAX_MIN;
    cfg->auto_dimming_en = 1U;
    cfg->cloud_enabled = 1U;
    cfg->sgp41_voc_warn = SYS_CONFIG_DEFAULT_VOC_WARN;
    cfg->sgp41_nox_warn = SYS_CONFIG_DEFAULT_NOX_WARN;
    cfg->sgp41_warn_sound_en = 1U;
    cfg->sgp41_warn_cooldown_min = SYS_CONFIG_DEFAULT_WARN_COOLDOWN_MIN;
    cfg->sd_warn_free_mb = SYS_CONFIG_DEFAULT_SD_WARN_FREE_MB;
    cfg->psram_window_hours = 24U;
    sys_config_sanitize(cfg);
}

bool sys_config_is_valid(const sys_config_t *cfg)
{
    return cfg != NULL && cfg->magic == SYS_CONFIG_MAGIC &&
           cfg->config_version == SYS_CONFIG_VERSION &&
           cfg->crc32 == config_crc(cfg, offsetof(sys_config_t, crc32));
}

bool sys_config_migrate_legacy_v1(const void *blob, size_t blob_len, sys_config_t *out)
{
    if (blob == NULL || out == NULL || blob_len != sizeof(sys_config_legacy_v1_t)) {
        return false;
    }
    sys_config_legacy_v1_t old;
    memcpy(&old, blob, sizeof(old));
    if (old.magic != SYS_CONFIG_MAGIC ||
        old.crc32 != config_crc(&old, offsetof(sys_config_legacy_v1_t, crc32))) {
        return false;
    }
    sys_config_load_defaults(out);
    memcpy(out->wifi_ssid, old.wifi_ssid, sizeof(out->wifi_ssid));
    memcpy(out->wifi_pass, old.wifi_pass, sizeof(out->wifi_pass));
    memcpy(out->server_url, old.server_url, sizeof(out->server_url));
    memcpy(out->ntp_server, old.ntp_server, sizeof(out->ntp_server));
    out->timezone_offset = old.timezone_offset;
    out->sht41_interval_sec = old.sht41_interval_sec ? old.sht41_interval_sec
                                                    : SYS_CONFIG_DEFAULT_SHT41_SEC;
    out->gy30_interval_sec = old.gy30_interval_sec ? old.gy30_interval_sec
                                                  : SYS_CONFIG_DEFAULT_GY30_SEC;
    out->log_interval_sec = old.log_interval_sec ? old.log_interval_sec
                                                : SYS_CONFIG_DEFAULT_LOG_SEC;
    out->eeprom_warn_pct = old.eeprom_warn_pct ? old.eeprom_warn_pct
                                               : SYS_CONFIG_DEFAULT_EEPROM_WARN_PCT;
    out->sd_sync_action = old.sd_sync_action;
    out->system_volume = old.system_volume;
    out->record_max_minutes = old.record_max_minutes ? old.record_max_minutes
                                                    : SYS_CONFIG_DEFAULT_REC_MAX_MIN;
    out->auto_dimming_en = old.auto_dimming_en;
    out->cloud_enabled = old.cloud_enabled;
    out->sd_warn_free_mb = old.sd_warn_free_mb ? old.sd_warn_free_mb
                                               : SYS_CONFIG_DEFAULT_SD_WARN_FREE_MB;
    out->psram_window_hours = old.psram_window_hours ? old.psram_window_hours : 24U;
    sys_config_sanitize(out);
    return true;
}
