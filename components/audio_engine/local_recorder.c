/* T-03-06：本地獨立錄音模組（DMA 分塊直寫 SD 卡 WAV）。
 * 麥克風 mono PCM 由 audio_engine VAD 路徑非阻塞推入 PSRAM 中繼 ring，
 * writer 任務（Core 1）以 4096B 分塊串流寫入 /sdcard/rec/ 下 WAV 檔。
 * 開始先寫 44B 虛擬 header，停止/上限/空間不足時回寫真實長度並
 * fsync 安全存檔；永不覆寫既有錄音、永不刪除錄音檔。 */
#include "local_recorder.h"
#include "local_recorder_priv.h"
#include "audio_engine_priv.h"

#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sd_media.h"

static const char *TAG = "local_recorder";

local_recorder_ctx_t g_local_rec = {
    .max_minutes = LOCAL_REC_DEFAULT_MINUTES,
    .last_reason = LOCAL_REC_STOP_NONE,
};

esp_err_t local_recorder_init(void)
{
    if (g_local_rec.initialized) return ESP_OK;
    g_local_rec.mutex = xSemaphoreCreateMutex();
    g_local_rec.done_sem = xSemaphoreCreateBinary();
    uint8_t *ring_buf = heap_caps_malloc(LOCAL_REC_RING_BYTES,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (g_local_rec.mutex == NULL || g_local_rec.done_sem == NULL ||
        ring_buf == NULL) {
        ESP_LOGW(TAG, "錄音模組初始化失敗（PSRAM/同步物件不足），錄音停用");
        return ESP_ERR_NO_MEM;
    }
    local_rec_ring_init(&g_local_rec.ring, ring_buf, LOCAL_REC_RING_BYTES);
    esp_err_t err = local_recorder_writer_start();
    if (err != ESP_OK) return err;
    g_local_rec.initialized = true;
    ESP_LOGI(TAG, "錄音模組就緒（PSRAM ring %uB，固定路徑 %s）",
             (unsigned)LOCAL_REC_RING_BYTES, LOCAL_RECORDER_DIR);
    return ESP_OK;
}

/* 音訊任務呼叫（VAD 路徑）：非阻塞推入 ring；溢位則請求安全停止，
 * 已錄部分由 writer 存檔，絕不阻塞或遺失已寫入 SD 的資料。 */
void local_recorder_push_mono(const int16_t *samples, size_t count)
{
    if (samples == NULL || count == 0U || !g_local_rec.running) return;
    size_t bytes = count * sizeof(int16_t);
    xSemaphoreTake(g_local_rec.mutex, portMAX_DELAY);
    bool running = g_local_rec.running && !g_local_rec.stop_requested;
    size_t accepted = running ? local_rec_ring_push(
                                    &g_local_rec.ring,
                                    (const uint8_t *)samples, bytes)
                              : bytes;
    xSemaphoreGive(g_local_rec.mutex);
    if (running && accepted < bytes) {
        ESP_LOGW(TAG, "PSRAM ring 溢位（SD 寫入跟不上），安全停止存檔");
        local_recorder_request_stop(LOCAL_REC_STOP_OVERFLOW);
    }
}

/* 依當下時間組檔名，同秒重名以序號避碰撞；回傳可用的新檔路徑。 */
static esp_err_t build_unique_path(char *out, size_t out_size)
{
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv); /* TZ 由 sensor_hub 設為 CST-8 */
    for (unsigned seq = 1U; seq <= 999U; seq++) {
        if (!local_rec_format_path(out, out_size, tmv.tm_year + 1900,
                                   tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour,
                                   tmv.tm_min, tmv.tm_sec, seq))
            return ESP_ERR_INVALID_ARG;
        struct stat st;
        if (stat(out, &st) != 0) return ESP_OK; /* 不存在才用，永不覆寫 */
    }
    return ESP_ERR_NO_MEM;
}

esp_err_t local_recorder_start(void)
{
    if (!g_local_rec.initialized) return ESP_ERR_INVALID_STATE;
    /* 全程持 mutex：與 finalize 的 running=false+done_sem 給出互斥，
     * 避免完成通知被新錄音誤食；錄音未啟動時 push 不取 mutex 不受影響。 */
    xSemaphoreTake(g_local_rec.mutex, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    FILE *fp = NULL;
    char path[LOCAL_REC_PATH_MAX] = {0};
    if (g_local_rec.running) {
        err = ESP_ERR_INVALID_STATE;
    } else if (!sd_media_is_mounted()) {
        ESP_LOGW(TAG, "SD 卡未掛載，無法開始錄音");
        err = ESP_ERR_INVALID_STATE;
    } else if (sd_media_get_free_mb() == 0U) {
        ESP_LOGW(TAG, "SD 空間不足（<1MB），拒絕開始錄音");
        err = ESP_ERR_NO_MEM;
    } else if (mkdir(LOCAL_RECORDER_DIR, 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "建立 %s 失敗 errno=%d", LOCAL_RECORDER_DIR, errno);
        err = ESP_FAIL;
    } else if ((err = build_unique_path(path, sizeof(path))) != ESP_OK) {
        /* err 已設定 */
    } else if ((fp = fopen(path, "wb")) == NULL) {
        ESP_LOGW(TAG, "建立錄音檔 %s 失敗 errno=%d", path, errno);
        err = ESP_FAIL;
    } else {
        uint8_t header[LOCAL_REC_WAV_HEADER_LEN];
        local_rec_wav_header(header, 0U); /* 虛擬 header，停止時回寫 */
        if (fwrite(header, 1, sizeof(header), fp) != sizeof(header) ||
            fflush(fp) != 0) {
            ESP_LOGW(TAG, "寫入虛擬 WAV header 失敗 errno=%d", errno);
            fclose(fp); /* 保留空檔不刪除，下次同秒以序號避開 */
            err = ESP_FAIL;
        }
    }
    local_recorder_state_cb_t cb = NULL;
    if (err == ESP_OK) {
        (void)xSemaphoreTake(g_local_rec.done_sem, 0); /* 排空舊完成通知 */
        local_rec_ring_init(&g_local_rec.ring, g_local_rec.ring.buf,
                            LOCAL_REC_RING_BYTES);
        g_local_rec.fp = fp;
        strncpy(g_local_rec.path, path, sizeof(g_local_rec.path) - 1U);
        g_local_rec.path[sizeof(g_local_rec.path) - 1U] = '\0';
        g_local_rec.data_bytes = 0U;
        g_local_rec.max_bytes =
            local_rec_max_data_bytes(g_local_rec.max_minutes);
        g_local_rec.stop_requested = false;
        g_local_rec.stop_reason = LOCAL_REC_STOP_NONE;
        cb = g_local_rec.state_cb;
        g_local_rec.running = true; /* 最後才開啟 push 入口 */
        ESP_LOGI(TAG, "開始錄音 %s（上限 %u 分鐘）", path,
                 (unsigned)g_local_rec.max_minutes);
    }
    xSemaphoreGive(g_local_rec.mutex);
    if (err == ESP_OK && cb != NULL) cb(true, LOCAL_REC_STOP_NONE);
    return err;
}

esp_err_t local_recorder_stop(void)
{
    if (!g_local_rec.running) return ESP_ERR_INVALID_STATE;
    local_recorder_request_stop(LOCAL_REC_STOP_MANUAL);
    if (xSemaphoreTake(g_local_rec.done_sem, pdMS_TO_TICKS(10000)) != pdTRUE)
        return ESP_ERR_TIMEOUT; /* writer 仍會完成存檔，不強制關檔 */
    return ESP_OK;
}

bool local_recorder_is_running(void) { return g_local_rec.running; }

void local_recorder_set_max_minutes(uint16_t minutes)
{
    g_local_rec.max_minutes = local_rec_clamp_minutes(minutes);
}

void local_recorder_register_state_cb(local_recorder_state_cb_t cb)
{
    g_local_rec.state_cb = cb;
}

local_recorder_stop_reason_t local_recorder_last_stop_reason(void)
{
    return g_local_rec.last_reason;
}

uint32_t local_recorder_data_bytes(void) { return g_local_rec.data_bytes; }

esp_err_t local_recorder_get_path(char *out, size_t out_size)
{
    if (out == NULL || out_size == 0U) return ESP_ERR_INVALID_ARG;
    if (g_local_rec.path[0] == '\0') return ESP_ERR_NOT_FOUND;
    strncpy(out, g_local_rec.path, out_size - 1U);
    out[out_size - 1U] = '\0';
    return ESP_OK;
}
