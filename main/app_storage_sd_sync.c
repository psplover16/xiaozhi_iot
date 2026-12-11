/* G-05 SD sync reader：與 writer 同一契約 /sdcard/logs/YYYYMMDD.bin raw
 * 32-byte records（見 sd_media_logger.h）。peek 只回 CRC 有效紀錄（損壞
 * 跳過並警告、尾端殘筆忽略）；ack 只推進已上傳確認範圍，offset 持久化
 * 至 NVS "sd_sync"，重開機不重複刪除/不遺失進度（persist 失敗時 RAM
 * 仍推進、回錯誤，重開機靠伺服器 seq 去重）。整檔 ACK 後依設定
 * DELETE 或改名 .synced（序號避碰撞）；無有效紀錄的損壞檔隔離 .bad
 * 保留、空檔刪除，永不靜默刪未同步資料。 */
#include "app_bridges.h"
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_log.h"
#include "nvs.h"
#include "board_bsp.h"
#include "sd_media.h"
#include "sd_media_logger.h"

static const char *TAG = "app_storage_sd";
#define SD_MUTEX_WAIT_MS 1000U
static uint32_t s_date = 0;        /* 目前檔案日期，0=未選 */
static uint32_t s_offset = 0;      /* 已 ACK byte offset（32 倍數） */
static size_t   s_peek_count = 0;  /* 上次 peek 回傳有效筆數 */
static uint32_t s_peek_end = 0;    /* ack 全部 peek 筆數後的 offset */
static bool     s_persist_loaded = false;

static bool lock_sd(void)
{
    SemaphoreHandle_t m = board_get_sd_mutex();
    return m == NULL ||
           xSemaphoreTake(m, pdMS_TO_TICKS(SD_MUTEX_WAIT_MS)) == pdTRUE;
}
static void unlock_sd(void)
{
    SemaphoreHandle_t m = board_get_sd_mutex();
    if (m != NULL) xSemaphoreGive(m);
}
static void path_of(uint32_t date, char *out, size_t len)
{
    snprintf(out, len, "%s/%08" PRIu32 ".bin", SD_LOG_DIR, date);
}

void app_storage_sd_reset(void)
{
    /* 只清 RAM 狀態；NVS ack 進度保留，下次 peek 還原（G-05）。 */
    s_date = 0; s_offset = 0; s_peek_count = 0; s_peek_end = 0;
    s_persist_loaded = false;
}

static void persist_save(void)
{
    nvs_handle_t nvs;
    if (nvs_open("sd_sync", NVS_READWRITE, &nvs) != ESP_OK) return;
    if (s_date == 0U) {
        (void)nvs_erase_key(nvs, "date");
        (void)nvs_erase_key(nvs, "offset");
    } else {
        (void)nvs_set_u32(nvs, "date", s_date);
        (void)nvs_set_u32(nvs, "offset", s_offset);
    }
    (void)nvs_commit(nvs);
    nvs_close(nvs);
}

static esp_err_t persist_save_checked(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("sd_sync", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_set_u32(nvs, "date", s_date);
    if (err == ESP_OK) err = nvs_set_u32(nvs, "offset", s_offset);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

static void persist_load_for(uint32_t date)
{
    s_offset = 0;
    if (!s_persist_loaded) {
        s_persist_loaded = true;
        nvs_handle_t nvs;
        uint32_t d = 0, off = 0;
        if (nvs_open("sd_sync", NVS_READONLY, &nvs) == ESP_OK) {
            bool ok = nvs_get_u32(nvs, "date", &d) == ESP_OK &&
                      nvs_get_u32(nvs, "offset", &off) == ESP_OK;
            nvs_close(nvs);
            if (ok && d == date && off % sizeof(sensor_record_t) == 0U) {
                s_offset = off;
                ESP_LOGI(TAG, "restored ack offset %" PRIu32 " for %08" PRIu32,
                         off, date);
                return;
            }
            if (ok && d != date) { /* 已處置檔案的殘留進度，清除 */
                uint32_t keep = s_date;
                s_date = 0; persist_save(); s_date = keep;
            }
        }
    }
}

static bool find_oldest_locked(uint32_t *out_date)
{
    DIR *dir = opendir(SD_LOG_DIR);
    if (dir == NULL) return false;
    uint32_t best = UINT32_MAX;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        uint32_t d;
        if (sd_log_name_parse_bin(ent->d_name, &d) && d < best) best = d;
    }
    closedir(dir);
    if (best == UINT32_MAX) return false;
    *out_date = best;
    return true;
}

/* 鎖內分塊掃描：自 start 起收集至多 max_collect 筆 CRC 有效紀錄，
 * 損壞筆跳過計數；out_end 為最後收集筆之後的 offset（無收集時為
 * 掃描終點）。out_buf 可為 NULL（只算 offset）。 */
static esp_err_t scan_valid_locked(const char *path, uint32_t start,
                                   size_t max_collect, sensor_record_t *out_buf,
                                   size_t *out_collected, uint32_t *out_end,
                                   size_t *out_corrupt)
{
    *out_collected = 0; *out_corrupt = 0; *out_end = start;
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) return ESP_ERR_NOT_FOUND;
    if (fseek(fp, (long)start, SEEK_SET) != 0) { fclose(fp); return ESP_FAIL; }
    sensor_record_t chunk[16];
    uint32_t pos = start;
    size_t n;
    while (*out_collected < max_collect &&
           (n = fread(chunk, sizeof(sensor_record_t), 16U, fp)) > 0U) {
        for (size_t i = 0; i < n && *out_collected < max_collect; i++) {
            pos += (uint32_t)sizeof(sensor_record_t);
            if (sensor_record_crc32_valid(&chunk[i])) {
                if (out_buf != NULL) out_buf[(*out_collected)] = chunk[i];
                (*out_collected)++;
                *out_end = pos;
            } else {
                (*out_corrupt)++;
            }
        }
        if (n < 16U) break;
    }
    fclose(fp);
    return ESP_OK;
}

esp_err_t app_storage_sd_peek_batch(sensor_record_t *out_buf, size_t max_count,
                                    size_t *out_count, void *ctx)
{
    (void)ctx;
    *out_count = 0U;
    s_peek_count = 0U;
    if (!sd_media_is_mounted() || max_count == 0U) return ESP_OK;

    for (int iter = 0; iter < 64; iter++) {
        if (s_date == 0U) {
            if (!lock_sd()) return ESP_ERR_TIMEOUT;
            bool found = find_oldest_locked(&s_date);
            unlock_sd();
            if (!found) return ESP_OK;
            persist_load_for(s_date);
        }
        char path[64];
        path_of(s_date, path, sizeof(path));
        if (!lock_sd()) return ESP_ERR_TIMEOUT;
        struct stat st;
        if (stat(path, &st) != 0) { /* 已處置/被移除：清進度換下一檔 */
            unlock_sd();
            s_date = 0; s_offset = 0; persist_save();
            continue;
        }
        uint32_t size = (uint32_t)st.st_size;
        uint32_t floor_size = size - size % (uint32_t)sizeof(sensor_record_t);
        if (size != floor_size)
            ESP_LOGW(TAG, "%s torn tail %u bytes ignored", path, size - floor_size);
        if (s_offset > floor_size) {
            ESP_LOGW(TAG, "%s ack offset beyond size, restarting file", path);
            s_offset = 0;
        }
        size_t collected = 0, corrupt = 0;
        uint32_t end = s_offset;
        esp_err_t err = scan_valid_locked(path, s_offset, max_count, out_buf,
                                          &collected, &end, &corrupt);
        unlock_sd();
        if (err != ESP_OK) return err;
        if (corrupt > 0U)
            ESP_LOGW(TAG, "%s skipped %u corrupt records", path,
                     (unsigned)corrupt);
        if (collected > 0U) {
            *out_count = collected;
            s_peek_count = collected;
            s_peek_end = end;
            return ESP_OK;
        }
        /* 無有效紀錄剩餘：空檔刪除；損壞/殘尾檔隔離保留，不上傳不靜刪 */
        if (size == 0U) {
            if (!lock_sd()) return ESP_ERR_TIMEOUT;
            (void)unlink(path);
            unlock_sd();
            err = ESP_OK;
        } else {
            err = sd_media_logger_quarantine(s_date, size);
        }
        if (err == ESP_ERR_INVALID_STATE) continue; /* 新 append，重新掃描 */
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) return err;
        s_date = 0; s_offset = 0; persist_save();
    }
    return ESP_ERR_INVALID_STATE; /* 檔案持續變動，下個同步週期重試 */
}

esp_err_t app_storage_sd_ack_batch(size_t count, void *ctx)
{
    (void)ctx;
    if (count == 0U || s_date == 0U || s_peek_count == 0U) return ESP_OK;
    if (count > s_peek_count) count = s_peek_count;
    char path[64];
    path_of(s_date, path, sizeof(path));
    uint32_t new_offset = s_peek_end;
    if (count < s_peek_count) { /* 部分 ACK：重掃算第 count 筆後 offset */
        if (!lock_sd()) return ESP_ERR_TIMEOUT;
        size_t collected = 0, corrupt = 0;
        esp_err_t err = scan_valid_locked(path, s_offset, count, NULL,
                                          &collected, &new_offset, &corrupt);
        unlock_sd();
        if (err != ESP_OK || collected != count) return ESP_FAIL;
    }
    if (!lock_sd()) return ESP_ERR_TIMEOUT;
    struct stat st;
    bool exists = stat(path, &st) == 0;
    uint32_t size = exists ? (uint32_t)st.st_size : 0U;
    uint32_t floor_size = size - size % (uint32_t)sizeof(sensor_record_t);
    unlock_sd();
    if (!exists) { s_date = 0; s_offset = 0; s_peek_count = 0; persist_save(); return ESP_OK; }

    if (new_offset >= floor_size) { /* 整檔 ACK 完成：依設定處置 */
        sys_config_t cfg;
        net_manager_get_config_copy(&cfg);
        esp_err_t err = sd_media_handle_sync_complete(
            s_date, (sd_sync_action_t)cfg.sd_sync_action, size);
        if (err == ESP_OK || err == ESP_ERR_NOT_FOUND) {
            s_date = 0; s_offset = 0; s_peek_count = 0; persist_save();
            return ESP_OK;
        }
        if (err != ESP_ERR_INVALID_STATE) return err;
        /* 處置前有新 append：保留檔案，offset 推進後繼續 peek 新資料 */
        ESP_LOGI(TAG, "%s grew during ack, keeping file", path);
    }
    s_offset = new_offset;
    s_peek_count = 0U;
    esp_err_t err = persist_save_checked();
    if (err != ESP_OK)
        ESP_LOGW(TAG, "ack offset persist failed (%s); RAM advanced, "
                 "reboot may re-upload (server dedups)", esp_err_to_name(err));
    return err;
}
