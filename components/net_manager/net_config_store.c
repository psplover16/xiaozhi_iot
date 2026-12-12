/**
 * @file net_config_store.c
 * @brief G-01: sys_config_t (NVS) single source of truth.
 *        Handles v2 load, legacy v1 blob migration, legacy wifi_en/cloud_en
 *        switch-key migration, and explicit default rebuild on invalid data.
 *        Split out of net_manager.c (was >300 lines, G-11 spirit).
 */
#include "net_manager_priv.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "esp_log.h"
#include "esp_system.h"

static const char *TAG = "net_cfg_store";

#define NVS_NAMESPACE_CFG "xiaozhi_cfg"
#define NVS_KEY_SYS_CFG   "sys_cfg"
#define NVS_KEY_WIFI_EN   "wifi_en"  /* legacy, migrated then erased */
#define NVS_KEY_CLOUD_EN  "cloud_en" /* legacy, migrated then erased */

static sys_config_t      s_cfg;
static SemaphoreHandle_t s_cfg_mutex = NULL;
static bool              s_loaded = false;

static void lock_cfg(void)
{
    if (s_cfg_mutex != NULL) {
        xSemaphoreTake(s_cfg_mutex, portMAX_DELAY);
    }
}

static void unlock_cfg(void)
{
    if (s_cfg_mutex != NULL) {
        xSemaphoreGive(s_cfg_mutex);
    }
}

/* Caller holds s_cfg_mutex (or boot, mutex not yet created):
 * sanitize -> NVS commit -> RAM assign as one atomic step. */
static esp_err_t save_config_locked(const sys_config_t *new_cfg,
                                    sys_config_t *out_saved)
{
    sys_config_t tmp = *new_cfg;
    sys_config_sanitize(&tmp); /* forces SGP41=1s, clamps, recomputes CRC */
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NAMESPACE_CFG, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(nvs, NVS_KEY_SYS_CFG, &tmp, sizeof(tmp));
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    if (err == ESP_OK) {
        s_cfg = tmp;
        s_loaded = true;
        if (out_saved != NULL) *out_saved = tmp;
    }
    return err;
}

esp_err_t net_mgr_save_config(const sys_config_t *new_cfg)
{
    if (new_cfg == NULL) return ESP_ERR_INVALID_ARG;
    lock_cfg();
    esp_err_t err = save_config_locked(new_cfg, NULL);
    unlock_cfg();
    return err;
}

esp_err_t net_mgr_update_config(net_cfg_mutator_t mutator, void *ctx,
                                sys_config_t *out_saved)
{
    if (mutator == NULL) return ESP_ERR_INVALID_ARG;
    lock_cfg();
    if (!s_loaded) sys_config_load_defaults(&s_cfg);
    sys_config_t candidate = s_cfg;
    esp_err_t err = mutator(&candidate, ctx);
    if (err == ESP_OK) err = save_config_locked(&candidate, out_saved);
    unlock_cfg();
    return err;
}

void net_manager_get_config_copy(sys_config_t *out_cfg)
{
    if (out_cfg == NULL) {
        return;
    }
    lock_cfg();
    if (!s_loaded) {
        sys_config_load_defaults(&s_cfg);
    }
    *out_cfg = s_cfg;
    unlock_cfg();
}

esp_err_t net_mgr_update_switches(bool wifi_enabled, bool cloud_enabled)
{
    lock_cfg();
    if (!s_loaded) sys_config_load_defaults(&s_cfg);
    if ((s_cfg.wifi_enabled != 0U) == wifi_enabled &&
        (s_cfg.cloud_enabled != 0U) == cloud_enabled) {
        unlock_cfg();
        return ESP_OK;
    }
    sys_config_t candidate = s_cfg;
    candidate.wifi_enabled = wifi_enabled ? 1U : 0U;
    candidate.cloud_enabled = cloud_enabled ? 1U : 0U;
    esp_err_t err = save_config_locked(&candidate, NULL);
    unlock_cfg();
    return err;
}

esp_err_t net_manager_set_system_volume(uint8_t percent)
{
    uint8_t v = (percent > 100U) ? 100U : percent;
    lock_cfg();
    if (!s_loaded) sys_config_load_defaults(&s_cfg);
    if (s_cfg.system_volume == v) {
        unlock_cfg();
        return ESP_OK;
    }
    sys_config_t candidate = s_cfg;
    candidate.system_volume = v;
    esp_err_t err = save_config_locked(&candidate, NULL);
    unlock_cfg();
    return err;
}

uint8_t net_manager_get_system_volume(void)
{
    sys_config_t cfg;
    net_manager_get_config_copy(&cfg);
    return cfg.system_volume;
}

void net_config_store_init(void)
{
    if (s_cfg_mutex == NULL) {
        s_cfg_mutex = xSemaphoreCreateMutex();
    }
    lock_cfg(); /* whole load/migrate/save under the config mutex */
    sys_config_load_defaults(&s_cfg);
    bool need_save = false;
    bool have_cfg = false;

    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE_CFG, NVS_READWRITE, &nvs) != ESP_OK) {
        ESP_LOGW(TAG, "NVS open failed, using factory defaults (not persisted)");
        s_loaded = true;
        unlock_cfg();
        return;
    }

    size_t len = 0;
    esp_err_t err = nvs_get_blob(nvs, NVS_KEY_SYS_CFG, NULL, &len);
    if (err == ESP_OK && len == sizeof(sys_config_t)) {
        sys_config_t loaded;
        size_t got = sizeof(loaded);
        if (nvs_get_blob(nvs, NVS_KEY_SYS_CFG, &loaded, &got) == ESP_OK &&
            sys_config_is_valid(&loaded)) {
            s_cfg = loaded;
            have_cfg = true;
            if (s_cfg.sgp41_interval_sec != SYS_CONFIG_DEFAULT_SGP41_SEC) {
                need_save = true;
            }
            sys_config_sanitize(&s_cfg);
        } else {
            ESP_LOGW(TAG, "sys_cfg v2 invalid (version/CRC), rebuilding defaults");
            need_save = true;
        }
    } else if (err == ESP_OK && len == sizeof(sys_config_legacy_v1_t)) {
        uint8_t blob[sizeof(sys_config_legacy_v1_t)];
        size_t got = sizeof(blob);
        if (nvs_get_blob(nvs, NVS_KEY_SYS_CFG, blob, &got) == ESP_OK &&
            sys_config_migrate_legacy_v1(blob, got, &s_cfg)) {
            ESP_LOGI(TAG, "Migrated legacy v1 sys_cfg to v2 (Wi-Fi/Base URL kept)");
            have_cfg = true;
            need_save = true;
        } else {
            ESP_LOGW(TAG, "Legacy sys_cfg invalid (magic/CRC), rebuilding defaults");
            need_save = true;
        }
    } else if (err == ESP_OK) {
        ESP_LOGW(TAG, "sys_cfg unknown length %u, rebuilding defaults", (unsigned)len);
        need_save = true;
    } else {
        ESP_LOGI(TAG, "No sys_cfg in NVS, initializing factory defaults");
        need_save = true;
    }

    /* Legacy switch keys were authoritative for wifi/cloud; fold them in once. */
    uint8_t legacy_val = 0;
    bool legacy_found = false;
    if (nvs_get_u8(nvs, NVS_KEY_WIFI_EN, &legacy_val) == ESP_OK) {
        s_cfg.wifi_enabled = legacy_val ? 1U : 0U;
        legacy_found = true;
    }
    if (nvs_get_u8(nvs, NVS_KEY_CLOUD_EN, &legacy_val) == ESP_OK) {
        s_cfg.cloud_enabled = legacy_val ? 1U : 0U;
        legacy_found = true;
    }
    if (legacy_found) {
        ESP_LOGI(TAG, "Migrated legacy wifi_en/cloud_en keys into sys_config_t");
        (void)nvs_erase_key(nvs, NVS_KEY_WIFI_EN);
        (void)nvs_erase_key(nvs, NVS_KEY_CLOUD_EN);
        (void)nvs_commit(nvs);
        need_save = true;
    }
    nvs_close(nvs);
    (void)have_cfg;
    sys_config_sanitize(&s_cfg);
    s_loaded = true;
    if (need_save) {
        (void)save_config_locked(&s_cfg, NULL);
    }
    unlock_cfg();
}

void net_mgr_get_config_copy(sys_config_t *out_cfg)
{
    net_manager_get_config_copy(out_cfg);
}

/* G-09 factory reset: erase only the sys_config namespace and restart.
 * Sensor records (EEPROM/SD), the synced watermark and the eFuse-MAC
 * Device ID are deliberately untouched (data-safety red line). After
 * reboot the defaults have no SSID, so first-setup AP auto-opens with
 * no idle timeout. Power loss mid-erase leaves an invalid/absent blob,
 * which boot already rebuilds as defaults. Does not return. */
esp_err_t net_mgr_factory_reset(void)
{
    lock_cfg(); /* erase + RAM defaults atomic vs concurrent saves */
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NAMESPACE_CFG, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_erase_all(nvs);
        if (err == ESP_OK) {
            err = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Factory reset NVS erase failed: %s", esp_err_to_name(err));
        unlock_cfg();
        return err; /* do not restart into a half-known state */
    }
    sys_config_load_defaults(&s_cfg);
    s_loaded = true;
    unlock_cfg();
    ESP_LOGW(TAG, "Factory reset: config erased, restarting");
    esp_restart();
    return ESP_OK; /* unreachable */
}
