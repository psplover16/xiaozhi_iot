/* G-05/G-11 拆分後 core：掛載/空間/格式偵測/播放分派。
 * WAV 播放 sd_media_wav.c、MP3 sd_media_mp3.c、log writer/處置
 * sd_media_logger.c、舊格式遷移 sd_media_legacy.c、純函式 sd_log_format.c。 */
#include "sd_media_priv.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <inttypes.h>
#include <sys/stat.h>
#include "board_config.h"
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "sd_media";
#define SD_MUTEX_TIMEOUT_MS 1000U

sd_media_ctx_t g_sd_ctx = {0};

bool sd_media_lock(void)
{
    SemaphoreHandle_t mtx = board_get_sd_mutex();
    if (mtx == NULL) return true;
    return xSemaphoreTake(mtx, pdMS_TO_TICKS(SD_MUTEX_TIMEOUT_MS)) == pdTRUE;
}

void sd_media_unlock(void)
{
    SemaphoreHandle_t mtx = board_get_sd_mutex();
    if (mtx != NULL) xSemaphoreGive(mtx);
}

esp_err_t sd_media_ensure_dir(const char *dir_path)
{
    struct stat st;
    if (stat(dir_path, &st) == 0)
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_FAIL;
    return mkdir(dir_path, 0775) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t sd_media_init(void)
{
    if (g_sd_ctx.mounted) return ESP_OK;
    if (!sd_media_lock()) return ESP_ERR_TIMEOUT;

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files              = 5,
        .allocation_unit_size   = 16 * 1024,
    };
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = (gpio_num_t)BOARD_PIN_SD_CS;
    slot_config.host_id = SPI2_HOST;

    esp_err_t err = esp_vfs_fat_sdspi_mount(SD_MOUNT_POINT, &host, &slot_config,
                                            &mount_config, &g_sd_ctx.card);
    if (err != ESP_OK) {
        g_sd_ctx.mounted = false;
        g_sd_ctx.card    = NULL;
        sd_media_unlock();
        /* 未插卡或掛載失敗僅記錄警告，嚴禁觸發重啟（允許降級運作） */
        ESP_LOGW(TAG, "MicroSD mount failed (%s), running in degraded storage mode",
                 esp_err_to_name(err));
        return err;
    }
    g_sd_ctx.mounted = true;
    (void)sd_media_ensure_dir(SD_LOG_DIR);
    sd_media_unlock();

    /* G-05：舊 sensor_offline 合併、舊 batch-header 隔離（失敗不阻擋掛載，
     * 未處理檔保留，下次開機重試）。 */
    if (sd_media_logger_migrate_legacy() != ESP_OK)
        ESP_LOGW(TAG, "legacy SD log migration deferred");
    ESP_LOGI(TAG, "MicroSD mounted at %s (free: %" PRIu32 " MB)",
             SD_MOUNT_POINT, sd_media_get_free_mb());
    return ESP_OK;
}

bool sd_media_is_mounted(void) { return g_sd_ctx.mounted; }

esp_err_t sd_media_free_bytes_locked(uint64_t *out_free_bytes)
{
    if (out_free_bytes == NULL) return ESP_ERR_INVALID_ARG;
    if (!g_sd_ctx.mounted) return ESP_ERR_INVALID_STATE;
    uint64_t total_bytes = 0ULL;
    return esp_vfs_fat_info(SD_MOUNT_POINT, &total_bytes, out_free_bytes);
}

uint32_t sd_media_get_free_mb(void)
{
    if (!g_sd_ctx.mounted || !sd_media_lock()) return 0U;
    uint64_t free_bytes = 0ULL;
    esp_err_t err = sd_media_free_bytes_locked(&free_bytes);
    sd_media_unlock();
    if (err != ESP_OK) return 0U;
    return (uint32_t)(free_bytes / (1024ULL * 1024ULL));
}

audio_format_t sd_media_detect_format(const char *filepath)
{
    if (filepath == NULL) return AUDIO_FMT_UNKNOWN;
    const char *ext = strrchr(filepath, '.');
    if (ext == NULL) return AUDIO_FMT_UNKNOWN;
    if (strcasecmp(ext, ".wav") == 0) return AUDIO_FMT_WAV;
    if (strcasecmp(ext, ".mp3") == 0) return AUDIO_FMT_MP3;
    return AUDIO_FMT_UNKNOWN;
}

esp_err_t sd_media_play_audio(const char *filepath)
{
    if (filepath == NULL) return ESP_ERR_INVALID_ARG;
    if (!g_sd_ctx.mounted || g_sd_ctx.playing) return ESP_ERR_INVALID_STATE;
    audio_format_t fmt = sd_media_detect_format(filepath);
    if (fmt == AUDIO_FMT_UNKNOWN) return ESP_ERR_NOT_SUPPORTED;
    g_sd_ctx.stop_requested = false;
    g_sd_ctx.playing        = true;
    esp_err_t err = (fmt == AUDIO_FMT_WAV) ? sd_media_play_wav_file(filepath)
                                           : sd_media_play_mp3_file(filepath);
    g_sd_ctx.playing = false;
    return err;
}

esp_err_t sd_media_play_audio_mem(const uint8_t *data, size_t len,
                                  audio_format_t fmt)
{
    if (data == NULL || len == 0U) return ESP_ERR_INVALID_ARG;
    if (fmt != AUDIO_FMT_WAV && fmt != AUDIO_FMT_MP3)
        return ESP_ERR_NOT_SUPPORTED;
    if (g_sd_ctx.playing) return ESP_ERR_INVALID_STATE;
    /* G-07：不檢查 mounted——TTS PSRAM 播放不得以 SD 為必要條件 */
    g_sd_ctx.stop_requested = false;
    g_sd_ctx.playing        = true;
    esp_err_t err = (fmt == AUDIO_FMT_WAV) ? sd_media_play_wav_mem(data, len)
                                           : sd_media_play_mp3_mem(data, len);
    g_sd_ctx.playing = false;
    return err;
}

void sd_media_stop_audio(void) { g_sd_ctx.stop_requested = true; }
bool sd_media_is_playing(void) { return g_sd_ctx.playing; }
