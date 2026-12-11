/* G-05 舊格式處置：
 * - 舊 batch-header log（12B header: magic 0xA55A/count/date/crc32 + payload，
 *   鏈式 append）：整鏈驗證通過才認定，隔離改名 .legacy，不上傳、不刪除。
 *   僅 magic 巧合而鏈驗證失敗者視為 raw 檔（不誤隔離）。
 * - 舊 /sdcard/sensor_offline/YYYYMMDD.bin（raw records）：掛載時合併進
 *   /sdcard/logs/，fsync+大小驗證後才刪來源；殘尾/舊 header 檔隔離保留。 */
#include "sd_media_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "sd_legacy";
#define LEGACY_MAGIC 0xA55AU
typedef struct __attribute__((packed)) {
    uint16_t magic;
    uint16_t record_count;
    uint32_t date_tag;
    uint32_t crc32;
} legacy_hdr_t;

/* 持鎖呼叫。整鏈（header+payload CRC）驗證通過才回 true。 */
bool sd_media_logger_file_is_legacy_batch(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) return false;
    bool legacy = false, first = true;
    for (;;) {
        legacy_hdr_t hdr;
        size_t n = fread(&hdr, 1U, sizeof(hdr), fp);
        if (n == 0U && !first) { legacy = true; break; } /* 鏈完整結束 */
        if (n != sizeof(hdr) || hdr.magic != LEGACY_MAGIC ||
            hdr.record_count == 0U || !sd_log_date_valid(hdr.date_tag))
            break;
        size_t bytes = (size_t)hdr.record_count * sizeof(sensor_record_t);
        uint8_t *payload = malloc(bytes);
        if (payload == NULL) break;
        bool ok = fread(payload, 1U, bytes, fp) == bytes &&
                  board_calc_crc32(payload, bytes) == hdr.crc32;
        free(payload);
        if (!ok) break;
        first = false;
    }
    fclose(fp);
    return legacy;
}

/* 持鎖：把舊目錄單檔合併進 logs；成功驗證後刪來源。 */
static esp_err_t merge_one_locked(const char *name, uint32_t date)
{
    char src[80], dst[64];
    snprintf(src, sizeof(src), "%s/%s", SD_LOG_LEGACY_DIR, name);
    snprintf(dst, sizeof(dst), "%s/%08" PRIu32 ".bin", SD_LOG_DIR, date);
    struct stat st;
    if (stat(src, &st) != 0) return ESP_ERR_NOT_FOUND;
    if (st.st_size == 0) return unlink(src) == 0 ? ESP_OK : ESP_FAIL;
    if (st.st_size % (long)sizeof(sensor_record_t) != 0 ||
        sd_media_logger_file_is_legacy_batch(src)) {
        ESP_LOGW(TAG, "legacy file %s unrecognized/torn, quarantined in place",
                 src);
        char bad[96];
        for (uint32_t n = 1U; n <= 9999U; n++) {
            if (n == 1U) snprintf(bad, sizeof(bad), "%s.bad", src);
            else snprintf(bad, sizeof(bad), "%s_%" PRIu32 ".bad", src, n);
            struct stat bst;
            if (stat(bad, &bst) != 0)
                return rename(src, bad) == 0 ? ESP_OK : ESP_FAIL;
        }
        return ESP_ERR_NO_MEM;
    }
    /* 目標檔若為舊 header 格式先隔離，避免 raw 混入 */
    struct stat dst_st;
    long dst_before = 0;
    if (stat(dst, &dst_st) == 0 && dst_st.st_size > 0) {
        if (sd_media_logger_file_is_legacy_batch(dst)) {
            esp_err_t err = sd_media_logger_rename_suffix_locked(date, ".legacy");
            if (err != ESP_OK) return err;
        } else {
            dst_before = dst_st.st_size -
                         dst_st.st_size % (long)sizeof(sensor_record_t);
            if (dst_before != dst_st.st_size) {
                ESP_LOGW(TAG, "%s torn tail truncated before merge", dst);
                if (truncate(dst, dst_before) != 0) return ESP_FAIL;
            }
        }
    }
    /* 冪等：上次合併落盤後未刪來源/中途斷電時，dst 檔尾已含 src 前綴，
     * 只補缺漏後綴，避免重複紀錄。 */
    size_t src_n = (size_t)st.st_size / sizeof(sensor_record_t);
    sensor_record_t *src_recs = malloc(src_n * sizeof(sensor_record_t));
    if (src_recs == NULL) return ESP_ERR_NO_MEM;
    FILE *in = fopen(src, "rb");
    if (in == NULL || fread(src_recs, sizeof(sensor_record_t), src_n, in) != src_n) {
        if (in) fclose(in);
        free(src_recs);
        return ESP_FAIL;
    }
    fclose(in);
    size_t dedup = 0U;
    size_t tail_n = (size_t)(dst_before / (long)sizeof(sensor_record_t));
    if (tail_n > src_n) tail_n = src_n;
    if (tail_n > 0U) {
        sensor_record_t *tail = malloc(tail_n * sizeof(sensor_record_t));
        FILE *dfp = fopen(dst, "rb");
        if (tail != NULL && dfp != NULL &&
            fseek(dfp, dst_before - (long)(tail_n * sizeof(sensor_record_t)),
                  SEEK_SET) == 0 &&
            fread(tail, sizeof(sensor_record_t), tail_n, dfp) == tail_n)
            dedup = sd_log_tail_dedup_count(tail, tail_n, src_recs, src_n);
        if (dfp) fclose(dfp);
        free(tail);
    }
    size_t copied = (src_n - dedup) * sizeof(sensor_record_t);
    esp_err_t err = ESP_OK;
    if (copied > 0U) {
        FILE *out = fopen(dst, "ab");
        if (out == NULL) { free(src_recs); return ESP_FAIL; }
        if (fwrite(&src_recs[dedup], sizeof(sensor_record_t), src_n - dedup,
                   out) != src_n - dedup ||
            fflush(out) != 0 || fsync(fileno(out)) != 0)
            err = ESP_FAIL;
        fclose(out);
    }
    free(src_recs);
    if (err == ESP_OK) { /* 大小驗證後才刪來源 */
        struct stat after;
        if (stat(dst, &after) != 0 ||
            after.st_size != dst_before + (long)copied)
            err = ESP_ERR_INVALID_SIZE;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "merge %s -> %s failed (%s), source retained",
                 src, dst, esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "merged legacy %s into %s (%u bytes, %u deduped)", src, dst,
             (unsigned)copied, (unsigned)dedup);
    return unlink(src) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t sd_media_logger_migrate_legacy(void)
{
    if (!g_sd_ctx.mounted) return ESP_ERR_INVALID_STATE;
    if (!sd_media_lock()) return ESP_ERR_TIMEOUT;
    esp_err_t err = sd_media_ensure_dir(SD_LOG_DIR);
    /* logs 內舊 header 檔先隔離（reader 只看 raw .bin） */
    DIR *dir = (err == ESP_OK) ? opendir(SD_LOG_DIR) : NULL;
    if (dir != NULL) {
        struct dirent *ent;
        char names[64][16];
        size_t cnt = 0;
        while ((ent = readdir(dir)) != NULL && cnt < 64U) {
            uint32_t d;
            if (sd_log_name_parse_bin(ent->d_name, &d))
                memcpy(names[cnt++], ent->d_name, 13U); /* 已驗證 12 字元檔名 */
        }
        closedir(dir);
        for (size_t i = 0; i < cnt; i++) {
            char path[64];
            uint32_t d = 0;
            (void)sd_log_name_parse_bin(names[i], &d);
            snprintf(path, sizeof(path), "%s/%s", SD_LOG_DIR, names[i]);
            struct stat st;
            if (stat(path, &st) == 0 && st.st_size > 0 &&
                sd_media_logger_file_is_legacy_batch(path)) {
                ESP_LOGW(TAG, "legacy batch-header %s quarantined", path);
                (void)sd_media_logger_rename_suffix_locked(d, ".legacy");
            }
        }
    }
    /* 舊目錄 raw 檔合併（有界掃描，避免開機耗時失控） */
    dir = opendir(SD_LOG_LEGACY_DIR);
    if (dir != NULL) {
        struct dirent *ent;
        char names[64][16];
        size_t cnt = 0;
        while ((ent = readdir(dir)) != NULL && cnt < 64U) {
            uint32_t d;
            if (sd_log_name_parse_bin(ent->d_name, &d))
                memcpy(names[cnt++], ent->d_name, 13U); /* 已驗證 12 字元檔名 */
        }
        closedir(dir);
        for (size_t i = 0; i < cnt; i++) {
            uint32_t d = 0;
            (void)sd_log_name_parse_bin(names[i], &d);
            if (merge_one_locked(names[i], d) != ESP_OK)
                ESP_LOGW(TAG, "legacy merge deferred: %s", names[i]);
        }
    }
    sd_media_unlock();
    return err;
}
