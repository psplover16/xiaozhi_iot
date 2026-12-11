/* G-05/T-02-05/T-02-06 SD log writer：/sdcard/logs/YYYYMMDD.bin raw
 * 32-byte records append（無 batch header）、fsync+read-back verify、
 * 尾端殘筆截除、重試尾端去重、.synced 序號處置、purge 最舊 .synced。
 * 格式契約見 sd_media_logger.h。 */
#include "sd_media_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include "esp_log.h"

static const char *TAG = "sd_logger";
#define REC_BYTES sizeof(sensor_record_t)

/* 鎖內：把 YYYYMMDD.bin 改名為 YYYYMMDD<ext> / _2<ext> / _3<ext>…（不覆寫） */
esp_err_t sd_media_logger_rename_suffix_locked(uint32_t date, const char *ext)
{
    char src[64], dst[64];
    snprintf(src, sizeof(src), "%s/%08" PRIu32 ".bin", SD_LOG_DIR, date);
    for (uint32_t n = 1U; n <= 9999U; n++) {
        if (n == 1U)
            snprintf(dst, sizeof(dst), "%s/%08" PRIu32 "%s", SD_LOG_DIR, date, ext);
        else
            snprintf(dst, sizeof(dst), "%s/%08" PRIu32 "_%" PRIu32 "%s",
                     SD_LOG_DIR, date, n, ext);
        struct stat st;
        if (stat(dst, &st) != 0) {
            if (rename(src, dst) != 0) return ESP_FAIL;
            ESP_LOGI(TAG, "%s -> %s", src, dst);
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

static esp_err_t disposition_locked(uint32_t date, uint32_t expected_size,
                                    const char *ext, bool delete_file)
{
    char path[64];
    snprintf(path, sizeof(path), "%s/%08" PRIu32 ".bin", SD_LOG_DIR, date);
    struct stat st;
    if (stat(path, &st) != 0) return ESP_ERR_NOT_FOUND;
    if ((uint32_t)st.st_size != expected_size) {
        ESP_LOGW(TAG, "%s size changed (%" PRIu32 " != %" PRIu32
                 "), disposition deferred", path,
                 (uint32_t)st.st_size, expected_size);
        return ESP_ERR_INVALID_STATE; /* 有新 append，勿處置未 ACK 資料 */
    }
    if (delete_file) return unlink(path) == 0 ? ESP_OK : ESP_FAIL;
    return sd_media_logger_rename_suffix_locked(date, ext);
}

esp_err_t sd_media_handle_sync_complete(uint32_t date, sd_sync_action_t action,
                                        uint32_t expected_size)
{
    if (!sd_log_date_valid(date)) return ESP_ERR_INVALID_ARG;
    if (!g_sd_ctx.mounted) return ESP_ERR_INVALID_STATE;
    if (!sd_media_lock()) return ESP_ERR_TIMEOUT;
    esp_err_t err = disposition_locked(date, expected_size, ".synced",
                                       action == SD_SYNC_ACTION_DELETE);
    sd_media_unlock();
    return err;
}

esp_err_t sd_media_logger_quarantine(uint32_t date, uint32_t expected_size)
{
    if (!sd_log_date_valid(date)) return ESP_ERR_INVALID_ARG;
    if (!g_sd_ctx.mounted) return ESP_ERR_INVALID_STATE;
    if (!sd_media_lock()) return ESP_ERR_TIMEOUT;
    ESP_LOGW(TAG, "quarantining unrecognized/corrupt log %08" PRIu32 ".bin", date);
    esp_err_t err = disposition_locked(date, expected_size, ".bad", false);
    sd_media_unlock();
    return err;
}

esp_err_t sd_media_append_records(uint32_t date, const sensor_record_t *records,
                                  size_t count)
{
    if (records == NULL || count == 0U || !sd_log_date_valid(date))
        return ESP_ERR_INVALID_ARG;
    for (size_t i = 0; i < count; i++)
        if (!sensor_record_crc32_valid(&records[i])) {
            ESP_LOGE(TAG, "refusing to append CRC-invalid record seq=%u",
                     records[i].seq_id);
            return ESP_ERR_INVALID_ARG;
        }
    if (!g_sd_ctx.mounted) return ESP_ERR_INVALID_STATE;
    if (!sd_media_lock()) return ESP_ERR_TIMEOUT;

    esp_err_t err = sd_media_ensure_dir(SD_LOG_DIR);
    char path[64];
    snprintf(path, sizeof(path), "%s/%08" PRIu32 ".bin", SD_LOG_DIR, date);
    struct stat st;
    if (err == ESP_OK && stat(path, &st) == 0 && st.st_size > 0 &&
        sd_media_logger_file_is_legacy_batch(path)) {
        ESP_LOGW(TAG, "legacy batch-header log %s quarantined, starting raw file",
                 path);
        err = sd_media_logger_rename_suffix_locked(date, ".legacy");
    }
    FILE *fp = (err == ESP_OK) ? fopen(path, "a+b") : NULL;
    if (fp == NULL) {
        sd_media_unlock();
        return err != ESP_OK ? err : ESP_FAIL;
    }
    long size = (fseek(fp, 0L, SEEK_END) == 0) ? ftell(fp) : -1L;
    if (size < 0L) { fclose(fp); sd_media_unlock(); return ESP_FAIL; }
    long floor_size = size - (size % (long)REC_BYTES);
    if (floor_size != size) { /* 斷電殘尾：截除，完整紀錄由 EEPROM 重送 */
        ESP_LOGW(TAG, "%s torn tail %ld bytes truncated", path, size - floor_size);
        if (ftruncate(fileno(fp), floor_size) != 0 || fsync(fileno(fp)) != 0) {
            fclose(fp); sd_media_unlock(); return ESP_FAIL;
        }
        size = floor_size;
    }
    /* 重試去重：檔尾已含 incoming 前綴（落盤後 watermark 未更新）只補後綴 */
    size_t dedup = 0U;
    size_t tail_n = (size_t)(size / (long)REC_BYTES);
    if (tail_n > count) tail_n = count;
    if (tail_n > 0U) {
        sensor_record_t *tail = malloc(tail_n * REC_BYTES);
        if (tail == NULL) { fclose(fp); sd_media_unlock(); return ESP_ERR_NO_MEM; }
        bool ok = fseek(fp, size - (long)(tail_n * REC_BYTES), SEEK_SET) == 0 &&
                  fread(tail, REC_BYTES, tail_n, fp) == tail_n;
        if (ok) dedup = sd_log_tail_dedup_count(tail, tail_n, records, count);
        free(tail);
        if (!ok) { fclose(fp); sd_media_unlock(); return ESP_FAIL; }
        if (dedup > 0U)
            ESP_LOGW(TAG, "%s tail already has %u records, appending %u",
                     path, (unsigned)dedup, (unsigned)(count - dedup));
    }
    size_t todo = count - dedup;
    err = ESP_OK;
    if (todo > 0U) {
        size_t wrote = fwrite(&records[dedup], REC_BYTES, todo, fp);
        if (wrote != todo || fflush(fp) != 0 || fsync(fileno(fp)) != 0)
            err = ESP_FAIL;
    }
    if (err == ESP_OK && todo > 0U) { /* read-back 逐筆比對 */
        if (fseek(fp, size, SEEK_SET) != 0) err = ESP_FAIL;
        for (size_t i = 0; err == ESP_OK && i < todo; i++) {
            sensor_record_t back;
            if (fread(&back, REC_BYTES, 1U, fp) != 1U ||
                memcmp(&back, &records[dedup + i], REC_BYTES) != 0 ||
                !sensor_record_crc32_valid(&back))
                err = ESP_ERR_INVALID_CRC;
        }
    }
    if (err != ESP_OK && todo > 0U) { /* 回滾本次 append，紀錄仍在 EEPROM */
        ESP_LOGE(TAG, "append to %s failed (%s), rolling back to %ld bytes",
                 path, esp_err_to_name(err), size);
        if (ftruncate(fileno(fp), size) == 0) (void)fsync(fileno(fp));
    }
    fclose(fp);
    sd_media_unlock();
    return err;
}

esp_err_t sd_media_append_offline_records(uint32_t date,
                                          const sensor_record_t *records,
                                          size_t count)
{
    return sd_media_append_records(date, records, count);
}

/* 鎖內找最舊 .synced（日期小、序號小優先），回傳檔名 */
static bool find_oldest_synced_locked(char *out, size_t out_len)
{
    DIR *dir = opendir(SD_LOG_DIR);
    if (dir == NULL) return false;
    uint32_t best_date = UINT32_MAX, best_suffix = UINT32_MAX;
    char best[40] = {0};
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        uint32_t d, s;
        if (!sd_log_name_parse_synced(ent->d_name, &d, &s)) continue;
        if (d < best_date || (d == best_date && s < best_suffix)) {
            best_date = d; best_suffix = s;
            snprintf(best, sizeof(best), "%.39s", ent->d_name);
        }
    }
    closedir(dir);
    if (best[0] == '\0') return false;
    snprintf(out, out_len, "%s/%s", SD_LOG_DIR, best);
    return true;
}

esp_err_t sd_media_purge_old_archives(uint32_t min_free_mb)
{
    if (!g_sd_ctx.mounted) return ESP_ERR_INVALID_STATE;
    for (int iter = 0; iter < 1024; iter++) {
        if (sd_media_get_free_mb() >= min_free_mb) return ESP_OK;
        if (!sd_media_lock()) return ESP_ERR_TIMEOUT;
        char path[80];
        bool found = find_oldest_synced_locked(path, sizeof(path));
        int rc = found ? unlink(path) : -1;
        sd_media_unlock();
        if (!found) break; /* 無 .synced 可刪：永不刪 .bin/錄音 */
        if (rc != 0) return ESP_FAIL;
        ESP_LOGW(TAG, "purged oldest synced archive %s (free < %" PRIu32 " MB)",
                 path, min_free_mb);
    }
    return sd_media_get_free_mb() >= min_free_mb ? ESP_OK : ESP_ERR_NO_MEM;
}
