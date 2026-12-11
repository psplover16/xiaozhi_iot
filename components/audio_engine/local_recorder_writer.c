/* T-03-06 writer 任務：Core 1 以 4096B 分塊將 PSRAM ring 串流寫入 SD，
 * 達 record_max_minutes 上限、SD 空間不足、寫入錯誤或手動停止時，
 * 排空 ring 後回寫真實 WAV header、fsync 並安全關檔（永不刪檔）。 */
#include "local_recorder_priv.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>
#include "esp_log.h"
#include "freertos/task.h"
#include "sd_media.h"

static const char *TAG = "local_rec_wr";

/* 每寫入約 128KB（約 4 秒）檢查一次 SD 剩餘空間，避免頻繁鎖 SD。 */
#define LOCAL_REC_FREE_CHECK_CHUNKS 32U

void local_recorder_request_stop(local_recorder_stop_reason_t reason)
{
    xSemaphoreTake(g_local_rec.mutex, portMAX_DELAY);
    if (g_local_rec.running && !g_local_rec.stop_requested) {
        g_local_rec.stop_requested = true;
        g_local_rec.stop_reason = reason;
    }
    xSemaphoreGive(g_local_rec.mutex);
}

/* 安全存檔：回寫 header 真實長度、fflush+fsync、關檔、通知等待者。 */
static void finalize_recording(void)
{
    FILE *fp = g_local_rec.fp;
    uint32_t data_bytes = g_local_rec.data_bytes;
    local_recorder_stop_reason_t reason = g_local_rec.stop_reason;
    if (fp != NULL) {
        uint8_t header[LOCAL_REC_WAV_HEADER_LEN];
        local_rec_wav_header(header, data_bytes);
        if (fseek(fp, 0L, SEEK_SET) != 0 ||
            fwrite(header, 1, sizeof(header), fp) != sizeof(header))
            ESP_LOGW(TAG, "回寫 WAV header 失敗 errno=%d（檔案保留）", errno);
        if (fflush(fp) != 0 || fsync(fileno(fp)) != 0)
            ESP_LOGW(TAG, "錄音 fsync 失敗 errno=%d（檔案保留）", errno);
        fclose(fp);
    }
    xSemaphoreTake(g_local_rec.mutex, portMAX_DELAY);
    g_local_rec.fp = NULL;
    g_local_rec.running = false;
    g_local_rec.stop_requested = false;
    g_local_rec.last_reason = reason;
    local_recorder_state_cb_t cb = g_local_rec.state_cb;
    /* done_sem 在 mutex 內給出，避免新 start 夾在 running=false 與
     * sem 給出之間而誤食完成通知（start 全程持 mutex 並排空 sem）。 */
    xSemaphoreGive(g_local_rec.done_sem);
    xSemaphoreGive(g_local_rec.mutex);
    ESP_LOGI(TAG, "錄音存檔完成 %s（%lu bytes，原因=%d）", g_local_rec.path,
             (unsigned long)data_bytes, (int)reason);
    if (cb != NULL) cb(false, reason);
}

/* 寫出一塊（至多 4096B 且不超過上限）；回傳是否應結束錄音。 */
static bool write_one_chunk(uint8_t *chunk, uint32_t *chunks_since_check)
{
    xSemaphoreTake(g_local_rec.mutex, portMAX_DELAY);
    size_t want = LOCAL_REC_CHUNK_BYTES;
    uint32_t remain = (g_local_rec.data_bytes < g_local_rec.max_bytes)
                          ? (g_local_rec.max_bytes - g_local_rec.data_bytes)
                          : 0U;
    if (want > remain) want = remain;
    size_t n = (want > 0U) ? local_rec_ring_pop(&g_local_rec.ring, chunk, want)
                           : 0U;
    bool stop_req = g_local_rec.stop_requested;
    size_t ring_left = g_local_rec.ring.count;
    xSemaphoreGive(g_local_rec.mutex);

    if (n > 0U) {
        errno = 0;
        size_t written = fwrite(chunk, 1, n, g_local_rec.fp);
        g_local_rec.data_bytes += (uint32_t)written;
        if (written < n) { /* SD 滿/拔卡：已寫部分安全存檔 */
            local_recorder_stop_reason_t reason = local_rec_stop_decision(
                g_local_rec.data_bytes, g_local_rec.max_bytes, 1U, true,
                errno == ENOSPC);
            ESP_LOGW(TAG, "錄音寫入失敗 errno=%d，安全存檔", errno);
            xSemaphoreTake(g_local_rec.mutex, portMAX_DELAY);
            if (!g_local_rec.stop_requested)
                g_local_rec.stop_reason = reason;
            g_local_rec.stop_requested = true;
            xSemaphoreGive(g_local_rec.mutex);
            return true;
        }
    }
    if (g_local_rec.data_bytes >= g_local_rec.max_bytes) {
        if (!stop_req)
            local_recorder_request_stop(LOCAL_REC_STOP_MAX_DURATION);
        return true;
    }
    if (++(*chunks_since_check) >= LOCAL_REC_FREE_CHECK_CHUNKS) {
        *chunks_since_check = 0U;
        /* 查詢回 0 含未掛載/查詢失敗：以寫入 ENOSPC 兜底前先安全停止，
         * 避免卡滿時 header 未回寫；已錄資料完整保留。 */
        if (!sd_media_is_mounted() || sd_media_get_free_mb() == 0U) {
            if (!stop_req)
                local_recorder_request_stop(LOCAL_REC_STOP_SD_FULL);
            return true;
        }
    }
    /* 手動/溢位停止：ring 排空才結束，確保尾音不遺失 */
    return stop_req && ring_left == 0U && n == 0U;
}

static void task_local_recorder_writer(void *arg)
{
    (void)arg;
    static uint8_t chunk[LOCAL_REC_CHUNK_BYTES];
    uint32_t chunks_since_check = 0U;
    while (1) {
        if (!g_local_rec.running) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (write_one_chunk(chunk, &chunks_since_check)) {
            /* 上限/空間/錯誤停止時 ring 殘留捨棄（已達上限或無法寫入），
             * 手動停止已在 write_one_chunk 內排空。 */
            finalize_recording();
            chunks_since_check = 0U;
            continue;
        }
        if (g_local_rec.ring.count == 0U)
            vTaskDelay(pdMS_TO_TICKS(10));
    }
}

esp_err_t local_recorder_writer_start(void)
{
    /* 音訊 Core 1，優先權低於 IO/SR(6) 避免搶佔即時路徑 */
    if (xTaskCreatePinnedToCore(task_local_recorder_writer, "local_rec_wr",
                                4096, NULL, 4, NULL, 1) != pdPASS)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
}
