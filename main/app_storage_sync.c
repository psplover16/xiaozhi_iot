#include "app_bridges.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"

#include "board_bsp.h"
#include "psram_cache.h"
#include "eeprom_blackbox.h"
#include "sd_media.h"
#include "sensor_hub.h"
#include "oled_ui.h"
#include "net_manager.h"

static const char *TAG = "app_storage";

#define SD_LOW_WARN_DEFAULT_MB  100U
#define SD_FULL_LIMIT_MB        20U

static SemaphoreHandle_t s_snap_mutex      = NULL;
static sensor_record_t   s_latest_rec      = {0};
static env_stats_t       s_latest_stats    = {0};
static bool              s_has_snapshot    = false;
static uint8_t           s_alert_flags     = STORAGE_ALERT_NONE;

static uint16_t s_ee_peek_count = 0;
static uint32_t s_ee_peek_epoch = 0;
static uint16_t s_ee_peek_last_seq = 0;

void app_storage_init_bridge(void)
{
    if (s_snap_mutex == NULL) {
        s_snap_mutex = xSemaphoreCreateMutex();
    }
}

static void refresh_alert_flags(uint8_t eeprom_flags)
{
    uint8_t flags = eeprom_flags;
    if (sd_media_is_mounted()) {
        uint32_t free_mb = sd_media_get_free_mb();
        if (free_mb < SD_FULL_LIMIT_MB) {
            flags |= (STORAGE_ALERT_SD_LOW | STORAGE_ALERT_SD_FULL);
        } else if (free_mb < SD_LOW_WARN_DEFAULT_MB) {
            flags |= STORAGE_ALERT_SD_LOW;
        }
    }
    s_alert_flags = flags;
    oled_ui_set_alert_flags(s_alert_flags);
}

void app_storage_on_sensor_record(const sensor_record_t *rec)
{
    if (rec == NULL) {
        return;
    }

    (void)psram_cache_push(rec);

    env_stats_t stats = {0};
    (void)psram_cache_get_stats(3600U, rec->timestamp, &stats);

    if (s_snap_mutex != NULL &&
        xSemaphoreTake(s_snap_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_latest_rec   = *rec;
        s_latest_stats = stats;
        s_has_snapshot = true;
        xSemaphoreGive(s_snap_mutex);
    }

    oled_ui_update_sensor(rec, &stats);
    oled_ui_adjust_contrast_by_lux(rec->lux);

    (void)net_manager_submit_record(rec);
}

esp_err_t app_storage_on_offline_record(const sensor_record_t *rec, void *ctx)
{
    (void)ctx;
    if (rec == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t ee_flags = STORAGE_ALERT_NONE;
    esp_err_t err = eeprom_bb_push_record(rec, &ee_flags);
    refresh_alert_flags(ee_flags);
    return err;
}

void app_storage_get_status(uint16_t *out_eeprom_cnt, bool *out_sd_mounted,
                            uint32_t *out_sd_free_mb, void *ctx)
{
    (void)ctx;
    if (out_eeprom_cnt != NULL) {
        *out_eeprom_cnt = eeprom_bb_get_record_count();
    }
    if (out_sd_mounted != NULL) {
        *out_sd_mounted = sd_media_is_mounted();
    }
    if (out_sd_free_mb != NULL) {
        *out_sd_free_mb = sd_media_is_mounted() ? sd_media_get_free_mb() : 0U;
    }
}

/* flush callback：回 ESP_OK 前 SD 必須已落盤驗證（sd_media 內部 fsync；
 * read-back verify 與跨日分檔見 G-04）。成功後模組更新 flushed watermark。 */
esp_err_t app_storage_eeprom_flush_to_sd(const sensor_record_t *records, size_t count)
{
    if (records == NULL || count == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!sd_media_is_mounted()) {
        ESP_LOGE(TAG, "EEPROM 滿載轉存失敗：SD 卡未掛載");
        return ESP_ERR_INVALID_STATE;
    }

    uint32_t free_mb = sd_media_get_free_mb();
    if (free_mb < SD_FULL_LIMIT_MB) {
        refresh_alert_flags(STORAGE_ALERT_EEPROM_80);
        ESP_LOGE(TAG, "SD 卡剩餘空間不足 %uMB，禁止寫入以保護檔案系統", SD_FULL_LIMIT_MB);
        return ESP_ERR_NO_MEM;
    }

    uint32_t date_ymd = sensor_hub_get_date_yyyymmdd(records[0].timestamp);
    esp_err_t err = sd_media_append_offline_records(date_ymd, records, count);
    if (err == ESP_OK) {
        refresh_alert_flags(STORAGE_ALERT_NONE);
    }
    return err;
}

/* G-03: peek 未同步最舊批次；ACK 後只推進 synced watermark，
 * 不再 clear_partition_b 抹除（slot 由 watermark 回收）。 */
static esp_err_t eeprom_sync_peek_batch(sensor_record_t *out_buf, size_t max_count,
                                        size_t *out_count, void *ctx)
{
    (void)ctx;
    *out_count = 0U;
    s_ee_peek_count = 0U;
    uint16_t total = eeprom_bb_get_unsynced_count();
    uint16_t n = (total < (uint16_t)max_count) ? total : (uint16_t)max_count;
    if (n == 0U) return ESP_OK;
    esp_err_t err = eeprom_bb_read_records(0U, out_buf, n);
    if (err == ESP_OK) {
        *out_count = n;
        s_ee_peek_count = n;
        s_ee_peek_epoch = sensor_record_get_epoch(&out_buf[n - 1U]);
        s_ee_peek_last_seq = out_buf[n - 1U].seq_id;
    }
    return err;
}

static esp_err_t eeprom_sync_ack_batch(size_t count, void *ctx)
{
    (void)ctx;
    if (count == 0U || s_ee_peek_count == 0U) return ESP_OK;
    if (count < s_ee_peek_count) {
        /* 部分 ACK：讀第 count 筆定 watermark 上限 */
        sensor_record_t rec;
        esp_err_t err = eeprom_bb_read_records((uint16_t)(count - 1U), &rec, 1U);
        if (err != ESP_OK) return err;
        return eeprom_bb_mark_synced(sensor_record_get_epoch(&rec), rec.seq_id);
    }
    esp_err_t err = eeprom_bb_mark_synced(s_ee_peek_epoch, s_ee_peek_last_seq);
    if (err == ESP_OK) {
        s_ee_peek_count = 0U;
        if (eeprom_bb_get_unsynced_count() == 0U)
            refresh_alert_flags(STORAGE_ALERT_NONE);
    }
    return err;
}

static void app_eeprom_warn_cb(uint16_t unsynced, bool full, bool legacy_pending)
{
    (void)unsynced;
    uint8_t flags = STORAGE_ALERT_EEPROM_WARN;
    if (full) flags |= STORAGE_ALERT_EEPROM_FULL;
    if (legacy_pending) flags |= STORAGE_ALERT_EEPROM_LEGACY;
    refresh_alert_flags(flags);
}

void app_storage_register_sync_sources(void)
{
    app_storage_sd_reset();
    s_ee_peek_count = 0U;
    eeprom_bb_register_warn_cb(app_eeprom_warn_cb);
    /* 開機舊佈局待遷移/已達警告門檻：SD 已掛載時嘗試轉存（G-03） */
    {
        eeprom_bb_status_t st;
        eeprom_bb_get_status(&st);
        if (st.legacy_pending || st.unsynced_count >= st.warn_threshold)
            (void)eeprom_bb_try_flush();
    }

    sync_engine_clear_sources();

    const sync_source_t src_sd = {
        .name              = "sd_offline_dir",
        .peek_oldest_batch = app_storage_sd_peek_batch,
        .ack_oldest_batch  = app_storage_sd_ack_batch,
        .ctx               = NULL,
    };
    const sync_source_t src_eeprom = {
        .name              = "eeprom_blackbox",
        .peek_oldest_batch = eeprom_sync_peek_batch,
        .ack_oldest_batch  = eeprom_sync_ack_batch,
        .ctx               = NULL,
    };

    (void)sync_engine_register_source(&src_sd);
    (void)sync_engine_register_source(&src_eeprom);
}

bool app_storage_get_latest_snapshot(sensor_record_t *out_rec, env_stats_t *out_stats)
{
    bool valid = false;
    if (s_snap_mutex != NULL &&
        xSemaphoreTake(s_snap_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        valid = s_has_snapshot;
        if (valid) {
            if (out_rec != NULL) {
                *out_rec = s_latest_rec;
            }
            if (out_stats != NULL) {
                *out_stats = s_latest_stats;
            }
        }
        xSemaphoreGive(s_snap_mutex);
    }
    return valid;
}