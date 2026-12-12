#include "audio_engine.h"
#include "audio_engine_priv.h"
#include "aec_ref.h"
#include "board_bsp.h"
#include "sd_media.h"
#include "audio_barge_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/i2s_std.h"
#ifndef BOARD_PIN_I2S_SPK_BCLK
#define BOARD_PIN_I2S_SPK_BCLK  15
#define BOARD_PIN_I2S_SPK_LRC   16
#define BOARD_PIN_I2S_SPK_DOUT  7
#endif
#define AUDIO_PATH_MAX_LEN      128U
#define TX_DMA_DESC_NUM         8
#define TX_DMA_FRAME_NUM        160U  /* 8*160=1280 frames (80ms@16kHz) */
typedef struct {
    TaskHandle_t tx_task;
    SemaphoreHandle_t tx_mutex, tx_done_sem;
    char pending_path[AUDIO_PATH_MAX_LEN];
    uint8_t *pending_tts_buf; /* G-07 PSRAM TTS，NULL=檔案播放 */
    size_t pending_tts_len;
    int pending_tts_fmt;
    uint32_t pending_tts_gen, tx_sample_rate;
    volatile bool tx_has_pending, tx_busy, tts_abort;
    volatile esp_err_t last_play_err;
    bool initialized;
} audio_tx_ctx_t;
static audio_tx_ctx_t s_tx = { .tx_sample_rate = 16000U };
static _Atomic bool s_barge_in_flag = false;
static const char *TAG = "audio_tx_ctrl";
bool audio_tx_ctrl_tts_aborted(void) { return s_tx.tts_abort; }
void audio_tx_ctrl_clear_tts_abort(void) { s_tx.tts_abort = false; }
bool audio_engine_is_barge_in(void) { return atomic_load(&s_barge_in_flag); }

bool audio_tx_ctrl_is_busy(void) { return s_tx.tx_busy; }
bool audio_engine_is_playing(void)
{ return s_tx.tx_busy || s_tx.tx_has_pending || sd_media_is_playing(); }

/* 持 tx_mutex 呼叫：取出被取代的未播 TTS（呼叫端釋放+發 REPLACED） */
static uint8_t *take_replaced_tts_locked(uint32_t *out_gen)
{
    uint8_t *old = s_tx.tx_has_pending ? s_tx.pending_tts_buf : NULL;
    *out_gen = old ? s_tx.pending_tts_gen : 0U;
    s_tx.pending_tts_buf = NULL;
    s_tx.pending_tts_len = 0U;
    s_tx.pending_tts_gen = 0U;
    return old;
}

void audio_engine_trigger_barge_in(void)
{
    int64_t t0_us = esp_timer_get_time();
    uint8_t *replaced = NULL;
    uint32_t replaced_gen = 0;
    atomic_store(&s_barge_in_flag, true);
    s_tx.tts_abort = true;
    if (s_tx.tx_mutex != NULL &&
        xSemaphoreTake(s_tx.tx_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        s_tx.tx_has_pending = false;
        replaced = take_replaced_tts_locked(&replaced_gen);
        xSemaphoreGive(s_tx.tx_mutex);
    }
    if (replaced != NULL) {
        free(replaced);
        audio_tts_mem_notify_finished(AUDIO_TTS_FINISHED_ABORTED, replaced_gen);
    }
    sd_media_stop_audio();          /* 播放迴圈下一 chunk 前退出 */
    (void)audio_i2s_tx_disable_flush(); /* 立停 DMA，auto_clear 清 FIFO 殘留 */
    aec_ref_flush();
    int64_t elapsed_us = esp_timer_get_time() - t0_us;
    if (!audio_barge_in_within_budget(elapsed_us))
        ESP_LOGW(TAG, "barge-in took %lld us (>50ms budget)", (long long)elapsed_us);
}

static void task_audio_tx(void *arg)
{
    (void)arg;
    char local_path[AUDIO_PATH_MAX_LEN];

    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        while (1) {
            xSemaphoreTake(s_tx.tx_mutex, portMAX_DELAY);
            if (!s_tx.tx_has_pending) {
                xSemaphoreGive(s_tx.tx_mutex);
                break;
            }
            strncpy(local_path, s_tx.pending_path, sizeof(local_path) - 1U);
            local_path[sizeof(local_path) - 1U] = '\0';
            uint8_t *tts_buf = s_tx.pending_tts_buf;
            size_t tts_len = s_tx.pending_tts_len;
            int tts_fmt = s_tx.pending_tts_fmt;
            uint32_t tts_gen = s_tx.pending_tts_gen;
            s_tx.pending_tts_buf = NULL;
            s_tx.pending_tts_len = 0U;
            s_tx.pending_tts_gen = 0U;
            s_tx.tx_has_pending = false;
            s_tx.tx_busy = true;
            xSemaphoreGive(s_tx.tx_mutex);

            esp_err_t err;
            if (atomic_load(&s_barge_in_flag)) {
                err = ESP_ERR_INVALID_STATE;
            } else if (tts_buf != NULL) {
                err = sd_media_play_audio_mem(tts_buf, tts_len,
                                              (audio_format_t)tts_fmt);
            } else {
                err = sd_media_play_audio(local_path);
            }
            s_tx.last_play_err = err;
            s_tx.tx_busy = false;
            if (tts_buf != NULL) {
                free(tts_buf);
                audio_tts_mem_notify_finished(
                    err == ESP_OK ? AUDIO_TTS_FINISHED_COMPLETED
                    : err == ESP_ERR_INVALID_STATE ? AUDIO_TTS_FINISHED_ABORTED
                                                   : AUDIO_TTS_FINISHED_ERROR,
                    tts_gen);
            }
            aec_ref_flush();
            xSemaphoreGive(s_tx.tx_done_sem);
        }
    }
}

esp_err_t audio_tx_ctrl_init(void)
{
    if (s_tx.initialized) {
        return ESP_OK;
    }
    s_tx.tx_mutex    = xSemaphoreCreateMutex();
    s_tx.tx_done_sem = xSemaphoreCreateBinary();
    if (!s_tx.tx_mutex || !s_tx.tx_done_sem) {
        return ESP_ERR_NO_MEM;
    }
    s_tx.initialized = true;
    return ESP_OK;
}

esp_err_t audio_tx_ctrl_start_task(void)
{
    if (!s_tx.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_tx.tx_task == NULL) {
        if (xTaskCreatePinnedToCore(task_audio_tx, "task_audio_tx", 4096,
                                    NULL, 5, &s_tx.tx_task, 1) != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

void audio_engine_apply_volume_pcm(int16_t *pcm, size_t sample_count)
{
    if (pcm == NULL || sample_count == 0U) return;
    audio_volume_apply_soft_clip(pcm, sample_count);
    /* 音量縮放後、緊貼 I2S TX DMA 寫入前一刻擷取立體聲交錯參考訊號 */
    if (sample_count >= 2U)
        aec_ref_write(pcm, sample_count / 2U, s_tx.tx_sample_rate, 2U);
}

esp_err_t audio_engine_reconfig_tx_rate(uint32_t sample_rate)
{
    if (sample_rate == 0U) return ESP_ERR_INVALID_ARG;
    if (sd_media_is_playing() || s_tx.tx_busy) return ESP_ERR_INVALID_STATE;

    s_tx.tx_sample_rate = sample_rate;
    i2s_chan_handle_t tx_chan = board_get_i2s_tx_chan();
    bool temp_alloc = false;

    if (tx_chan == NULL) {
        i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
        chan_cfg.dma_desc_num = TX_DMA_DESC_NUM;
        chan_cfg.dma_frame_num = TX_DMA_FRAME_NUM;
        chan_cfg.auto_clear = true;
        if (i2s_new_channel(&chan_cfg, &tx_chan, NULL) != ESP_OK) return ESP_FAIL;

        i2s_std_config_t std_cfg = {
            .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
            .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
            .gpio_cfg = {
                .mclk = I2S_GPIO_UNUSED,
                .bclk = (gpio_num_t)BOARD_PIN_I2S_SPK_BCLK,
                .ws   = (gpio_num_t)BOARD_PIN_I2S_SPK_LRC,
                .dout = (gpio_num_t)BOARD_PIN_I2S_SPK_DOUT,
                .din  = I2S_GPIO_UNUSED,
                .invert_flags = {false, false, false},
            },
        };
        if (i2s_channel_init_std_mode(tx_chan, &std_cfg) != ESP_OK) {
            i2s_del_channel(tx_chan);
            return ESP_FAIL;
        }
        temp_alloc = true;
    }

    esp_err_t dis_err = i2s_channel_disable(tx_chan);
    if (dis_err != ESP_OK && dis_err != ESP_ERR_INVALID_STATE) {
        if (temp_alloc) i2s_del_channel(tx_chan);
        return dis_err;
    }

    i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    esp_err_t err = i2s_channel_reconfig_std_clock(tx_chan, &clk_cfg);
    if (err == ESP_OK) {
        err = i2s_channel_enable(tx_chan);
        (void)i2s_channel_disable(tx_chan);
    }
    if (temp_alloc) i2s_del_channel(tx_chan);
    return err;
}

esp_err_t audio_engine_play_file(const char *filepath)
{
    if (!s_tx.initialized || filepath == NULL) return ESP_ERR_INVALID_ARG;
    if (s_tx.tx_task == NULL) return ESP_ERR_INVALID_STATE;
    atomic_store(&s_barge_in_flag, false);
    s_tx.tts_abort = false;

    if (sd_media_is_playing() || s_tx.tx_busy) {
        (void)audio_engine_stop_playback();
    }
    xSemaphoreTake(s_tx.tx_mutex, portMAX_DELAY);
    uint32_t replaced_gen = 0;
    uint8_t *replaced = take_replaced_tts_locked(&replaced_gen);
    strncpy(s_tx.pending_path, filepath, sizeof(s_tx.pending_path) - 1U);
    s_tx.pending_path[sizeof(s_tx.pending_path) - 1U] = '\0';
    s_tx.tx_has_pending = true;
    (void)xSemaphoreTake(s_tx.tx_done_sem, 0);
    xSemaphoreGive(s_tx.tx_mutex);
    if (replaced != NULL) {
        free(replaced);
        audio_tts_mem_notify_finished(AUDIO_TTS_FINISHED_REPLACED, replaced_gen);
    }
    xTaskNotifyGive(s_tx.tx_task);
    return ESP_OK;
}

esp_err_t audio_tx_ctrl_queue_tts_mem(uint8_t *buf, size_t len, int fmt,
                                      uint32_t gen)
{
    if (!s_tx.initialized || buf == NULL || len == 0U)
        return ESP_ERR_INVALID_ARG;
    if (s_tx.tx_task == NULL) return ESP_ERR_INVALID_STATE;
    atomic_store(&s_barge_in_flag, false);
    s_tx.tts_abort = false;
    xSemaphoreTake(s_tx.tx_mutex, portMAX_DELAY);
    uint32_t replaced_gen = 0;
    uint8_t *replaced = take_replaced_tts_locked(&replaced_gen);
    s_tx.pending_tts_buf = buf;
    s_tx.pending_tts_len = len;
    s_tx.pending_tts_fmt = fmt;
    s_tx.pending_tts_gen = gen;
    s_tx.tx_has_pending = true;
    (void)xSemaphoreTake(s_tx.tx_done_sem, 0);
    xSemaphoreGive(s_tx.tx_mutex);
    if (replaced != NULL) {
        free(replaced);
        audio_tts_mem_notify_finished(AUDIO_TTS_FINISHED_REPLACED, replaced_gen);
    }
    xTaskNotifyGive(s_tx.tx_task);
    return ESP_OK;
}

esp_err_t audio_engine_play_file_sync(const char *filepath, uint32_t timeout_ms)
{
    esp_err_t err = audio_engine_play_file(filepath);
    if (err != ESP_OK) return err;
    if (xSemaphoreTake(s_tx.tx_done_sem, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        (void)audio_engine_stop_playback();
        return ESP_ERR_TIMEOUT;
    }
    return s_tx.last_play_err;
}

esp_err_t audio_engine_stop_playback(void)
{
    audio_engine_trigger_barge_in();

    for (uint32_t elapsed = 0; elapsed < 50U; elapsed += 5U) {
        if (!sd_media_is_playing() && !s_tx.tx_busy) {
            aec_ref_flush();
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return (!sd_media_is_playing() && !s_tx.tx_busy) ? ESP_OK : ESP_ERR_TIMEOUT;
}
