/* G-04 EEPROM 整批轉存 SD 交易流程：
 * - 依每筆 timestamp 的 UTC+8 日期分組（連續同日為一組，保持 seq 前綴
 *   語意），逐組 append /sdcard/logs/YYYYMMDD.bin；每組 fsync+read-back
 *   驗證成功才計入 *out_flushed，EEPROM 模組據此推進 last_flushed
 *   watermark。任一組失敗即停：已成功前綴不重送、失敗後段保留未同步。
 * - 落盤後 watermark 未更新就斷電：重試時 SD 檔尾去重（G-05）避免重複。
 *   時鐘大幅跳動造成日期 A-B-A 時，A 檔可能重複一組，靠雲端 seq 去重。
 * - 無 SD / 空間不足：不寫入、保留 EEPROM 並警告；空間低於
 *   sd_warn_free_mb 先 purge 最舊 .synced（永不刪未同步 .bin/錄音）。
 * - timestamp=0（未校時）歸檔 19700101 並警告，不丟棄資料。 */
#include "app_bridges.h"
#include <inttypes.h>
#include "esp_log.h"
#include "sd_media.h"
#include "sd_media_logger.h"

static const char *TAG = "app_flush";

/* UTC+8 日期（純函式，不依賴 TZ 環境）：civil-from-days 演算法。 */
uint32_t app_storage_date_utc8(uint32_t unix_ts)
{
    int64_t days = (int64_t)((unix_ts + 8U * 3600U) / 86400U);
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint32_t doe = (uint32_t)(z - era * 146097);
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint32_t mp = (5 * doy + 2) / 153;
    uint32_t d = doy - (153 * mp + 2) / 5 + 1;
    uint32_t m = mp < 10U ? mp + 3U : mp - 9U;
    if (m <= 2U) y++;
    return (uint32_t)y * 10000U + m * 100U + d;
}

esp_err_t app_storage_eeprom_flush_to_sd(const sensor_record_t *records,
                                         size_t count, size_t *out_flushed)
{
    if (out_flushed == NULL) return ESP_ERR_INVALID_ARG;
    *out_flushed = 0U;
    if (records == NULL || count == 0U) return ESP_ERR_INVALID_ARG;
    if (!sd_media_is_mounted()) {
        ESP_LOGW(TAG, "EEPROM flush deferred: SD not mounted, %u records retained",
                 (unsigned)count);
        app_storage_refresh_alert_flags(STORAGE_ALERT_EEPROM_WARN);
        return ESP_ERR_INVALID_STATE;
    }
    sys_config_t cfg;
    net_manager_get_config_copy(&cfg);
    if (sd_media_get_free_mb() < cfg.sd_warn_free_mb) {
        esp_err_t purge_err = sd_media_purge_old_archives(cfg.sd_warn_free_mb);
        ESP_LOGW(TAG, "SD free below %" PRIu32 " MB, purge oldest .synced: %s",
                 (uint32_t)cfg.sd_warn_free_mb, esp_err_to_name(purge_err));
    }
    if (sd_media_get_free_mb() == 0U) {
        ESP_LOGE(TAG, "SD full: flush deferred, %u records retained in EEPROM",
                 (unsigned)count);
        app_storage_refresh_alert_flags(STORAGE_ALERT_EEPROM_WARN |
                                        STORAGE_ALERT_SD_LOW |
                                        STORAGE_ALERT_SD_FULL);
        return ESP_ERR_NO_MEM;
    }
    size_t i = 0U;
    while (i < count) {
        uint32_t date = app_storage_date_utc8(records[i].timestamp);
        if (records[i].timestamp == 0U)
            ESP_LOGW(TAG, "record seq=%u has no timestamp, archiving to %08"
                     PRIu32, records[i].seq_id, date);
        size_t j = i + 1U;
        while (j < count &&
               app_storage_date_utc8(records[j].timestamp) == date)
            j++;
        esp_err_t err = sd_media_append_records(date, &records[i], j - i);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "flush group %08" PRIu32 " (%u records) failed: %s; "
                     "%u already on SD, rest retained unsynced",
                     date, (unsigned)(j - i), esp_err_to_name(err),
                     (unsigned)*out_flushed);
            app_storage_refresh_alert_flags(STORAGE_ALERT_EEPROM_WARN |
                                            STORAGE_ALERT_SD_LOW);
            return err;
        }
        *out_flushed += j - i;
        i = j;
    }
    app_storage_refresh_alert_flags(STORAGE_ALERT_NONE);
    return ESP_OK;
}
