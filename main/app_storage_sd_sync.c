/* SD 離線檔補傳來源（自 app_storage_sync.c 拆出，單檔 <=300 行）。
 * 格式/目錄統一與 .synced 處置見 G-04/G-05，本檔僅搬移既有行為。 */
#include "app_bridges.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_log.h"
#include "board_bsp.h"
#include "sd_media.h"

static const char *TAG = "app_storage_sd";
#define SD_OFFLINE_DIR "/sdcard/sensor_offline"
#define SD_MUTEX_WAIT_MS 1000U
static char s_sd_cur_file[64] = {0};
static size_t s_sd_cur_offset = 0;

void app_storage_sd_reset(void)
{
    s_sd_cur_file[0] = '\0';
    s_sd_cur_offset = 0U;
}

static bool is_valid_offline_bin(const char *name)
{
    if (name == NULL || strlen(name) != 12U) {
        return false;
    }
    for (size_t i = 0; i < 8U; i++) {
        if (!isdigit((unsigned char)name[i])) {
            return false;
        }
    }
    return (strcmp(name + 8U, ".bin") == 0);
}

static bool find_oldest_sd_file_locked(char *out_path, size_t out_len)
{
    DIR *dir = opendir(SD_OFFLINE_DIR);
    if (dir == NULL) {
        return false;
    }

    char oldest_name[16] = {0};
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (!is_valid_offline_bin(ent->d_name)) {
            continue;
        }
        if (oldest_name[0] == '\0' || strcmp(ent->d_name, oldest_name) < 0) {
            strncpy(oldest_name, ent->d_name, sizeof(oldest_name) - 1U);
            oldest_name[sizeof(oldest_name) - 1U] = '\0';
        }
    }
    closedir(dir);

    if (oldest_name[0] == '\0') {
        return false;
    }
    snprintf(out_path, out_len, "%s/%s", SD_OFFLINE_DIR, oldest_name);
    return true;
}

esp_err_t app_storage_sd_peek_batch(sensor_record_t *out_buf, size_t max_count,
                                    size_t *out_count, void *ctx)
{
    (void)ctx;
    *out_count = 0U;

    if (!sd_media_is_mounted()) {
        return ESP_OK;
    }

    SemaphoreHandle_t sd_mtx = board_get_sd_mutex();
    if (sd_mtx == NULL ||
        xSemaphoreTake(sd_mtx, pdMS_TO_TICKS(SD_MUTEX_WAIT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    while (1) {
        if (s_sd_cur_file[0] == '\0') {
            if (!find_oldest_sd_file_locked(s_sd_cur_file, sizeof(s_sd_cur_file))) {
                break;
            }
            s_sd_cur_offset = 0U;
        }

        FILE *fp = fopen(s_sd_cur_file, "rb");
        if (fp == NULL) {
            s_sd_cur_file[0] = '\0';
            s_sd_cur_offset  = 0U;
            break;
        }

        (void)fseek(fp, (long)s_sd_cur_offset, SEEK_SET);
        size_t n = fread(out_buf, sizeof(sensor_record_t), max_count, fp);
        fclose(fp);

        if (n == 0U) {
            (void)unlink(s_sd_cur_file);
            s_sd_cur_file[0] = '\0';
            s_sd_cur_offset  = 0U;
            continue;
        }

        *out_count = n;
        break;
    }

    xSemaphoreGive(sd_mtx);
    return ESP_OK;
}

esp_err_t app_storage_sd_ack_batch(size_t count, void *ctx)
{
    (void)ctx;
    if (s_sd_cur_file[0] == '\0' || count == 0U) {
        return ESP_OK;
    }

    SemaphoreHandle_t sd_mtx = board_get_sd_mutex();
    if (sd_mtx == NULL ||
        xSemaphoreTake(sd_mtx, pdMS_TO_TICKS(SD_MUTEX_WAIT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    s_sd_cur_offset += count * sizeof(sensor_record_t);

    struct stat st;
    if (stat(s_sd_cur_file, &st) == 0 && s_sd_cur_offset >= (size_t)st.st_size) {
        ESP_LOGI(TAG, "離線日誌 %s 已 100%% 補傳並獲 ACK，執行刪除", s_sd_cur_file);
        (void)unlink(s_sd_cur_file);
        s_sd_cur_file[0] = '\0';
        s_sd_cur_offset  = 0U;
    }

    xSemaphoreGive(sd_mtx);
    return ESP_OK;
}

