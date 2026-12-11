#include "audio_engine.h"
#include "audio_engine_priv.h"
#include "aec_ref.h"
#include "audio_pcm_format.h"
#include "board_bsp.h"

#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "audio_engine";

/* 錄音與 VAD 參數設定（16 kHz 16-bit 單聲道） */
#define AUDIO_RX_SAMPLE_RATE    16000U
#define AUDIO_CHUNK_FRAMES      512U
#define AUDIO_PSRAM_BUF_BYTES   (320U * 1024U)

#define VAD_START_HOLD_MS       150U
#define VAD_END_SILENCE_MS      800U
#define VAD_MIN_NOISE_FLOOR     60.0f
#define VAD_SNR_MULTIPLIER      2.4f
#define VAD_MIN_MARGIN_RMS      140.0f

typedef struct {
    TaskHandle_t            io_task;
    QueueHandle_t           cmd_queue;
    SemaphoreHandle_t       buf_mutex;
    SemaphoreHandle_t       vad_mutex;

    voice_cmd_callback_t    cmd_cb;
    audio_event_callback_t  event_cb;
    audio_pcm_tap_cb_t      pcm_tap_cb;

    int16_t                *psram_rec_buf;
    size_t                  rec_write_samples;
    size_t                  rec_max_samples;

    float                   noise_floor_rms;
    bool                    in_speech;
    uint32_t                speech_hold_ms;
    uint32_t                silence_hold_ms;
    volatile bool           afe_mono_active;
    bool                    initialized;
} audio_rx_ctx_t;

static audio_rx_ctx_t s_rx = {0};

static float calc_mono_rms(const int16_t *pcm, size_t count)
{
    if (count == 0U) return 0.0f;
    uint64_t sum_sq = 0;
    for (size_t i = 0; i < count; i++) {
        int32_t s = pcm[i];
        sum_sq += (uint64_t)(s * s);
    }
    return sqrtf((float)sum_sq / (float)count);
}

static void append_psram_mono(const int16_t *mono_samples, size_t sample_count)
{
    if (!s_rx.psram_rec_buf || sample_count == 0U) return;
    size_t remain = s_rx.rec_max_samples - s_rx.rec_write_samples;
    size_t to_copy = (sample_count < remain) ? sample_count : remain;
    if (to_copy > 0U) {
        memcpy(&s_rx.psram_rec_buf[s_rx.rec_write_samples], mono_samples,
               to_copy * sizeof(int16_t));
        s_rx.rec_write_samples += to_copy;
    }
}

/* T-03-04：喚醒觸發時將 500ms preroll 導出至錄音緩衝最前段。
 * 呼叫端須持 buf_mutex；extract 同時清空環形緩衝。 */
static void flush_preroll_to_psram(void)
{
    if (!s_rx.psram_rec_buf) return;
    s_rx.rec_write_samples =
        audio_preroll_extract(s_rx.psram_rec_buf, s_rx.rec_max_samples);
}

static void process_mono_vad(const int16_t *mono_pcm, size_t count, float override_rms)
{
    if (mono_pcm == NULL || count == 0U) return;
    local_recorder_push_mono(mono_pcm, count); /* T-03-06 非阻塞餵入 */

    float rms = (override_rms >= 0.0f) ? override_rms : calc_mono_rms(mono_pcm, count);
    uint32_t frame_ms = (uint32_t)((count * 1000U) / AUDIO_RX_SAMPLE_RATE);
    if (frame_ms == 0U) frame_ms = 1U;

    xSemaphoreTake(s_rx.vad_mutex, portMAX_DELAY);
    /* T-03-05：listening window 內閾值 +20% 防噪音誤觸 */
    float dyn_threshold = (s_rx.noise_floor_rms * VAD_SNR_MULTIPLIER +
                           VAD_MIN_MARGIN_RMS) *
                          voice_chat_vad_threshold_scale();
    bool is_voice = (rms > dyn_threshold);

    if (!s_rx.in_speech) {
        if (!is_voice) {
            float alpha = (rms < s_rx.noise_floor_rms) ? 0.08f : 0.015f;
            s_rx.noise_floor_rms = (1.0f - alpha) * s_rx.noise_floor_rms + alpha * rms;
            if (s_rx.noise_floor_rms < VAD_MIN_NOISE_FLOOR)
                s_rx.noise_floor_rms = VAD_MIN_NOISE_FLOOR;
        }
        audio_preroll_push(mono_pcm, count);

        if (is_voice) {
            s_rx.speech_hold_ms += frame_ms;
            if (s_rx.speech_hold_ms >= VAD_START_HOLD_MS) {
                xSemaphoreTake(s_rx.buf_mutex, portMAX_DELAY);
                flush_preroll_to_psram();
                xSemaphoreGive(s_rx.buf_mutex);

                s_rx.in_speech = true;
                s_rx.silence_hold_ms = 0U;
                (void)voice_chat_on_speech_start(); /* 窗內追問消費視窗 */
                if (s_rx.event_cb) s_rx.event_cb(AUDIO_EVENT_SPEECH_START, 0);
            }
        } else {
            s_rx.speech_hold_ms = 0U;
        }
    } else {
        xSemaphoreTake(s_rx.buf_mutex, portMAX_DELAY);
        append_psram_mono(mono_pcm, count);
        size_t cur_bytes = s_rx.rec_write_samples * sizeof(int16_t);
        bool buf_full = (s_rx.rec_write_samples >= s_rx.rec_max_samples);
        xSemaphoreGive(s_rx.buf_mutex);

        s_rx.silence_hold_ms = is_voice ? 0U : (s_rx.silence_hold_ms + frame_ms);
        if (s_rx.silence_hold_ms >= VAD_END_SILENCE_MS || buf_full) {
            s_rx.in_speech = false;
            s_rx.speech_hold_ms = 0U;
            s_rx.silence_hold_ms = 0U;
            if (s_rx.event_cb) s_rx.event_cb(AUDIO_EVENT_SPEECH_END, cur_bytes);
        }
    }
    xSemaphoreGive(s_rx.vad_mutex);
}

void audio_engine_push_afe_mono(const int16_t *mono_pcm, size_t sample_count)
{
    if (!s_rx.initialized || mono_pcm == NULL || sample_count == 0U) return;
    s_rx.afe_mono_active = true;
    process_mono_vad(mono_pcm, sample_count, -1.0f);
}

static void process_dual_mic_fallback(const int16_t *stereo_pcm, size_t frames)
{
    uint64_t sq_l = 0, sq_r = 0;
    int16_t mono_chunk[AUDIO_CHUNK_FRAMES];
    for (size_t i = 0; i < frames; i++) {
        int32_t l = stereo_pcm[i * 2U];
        int32_t r = stereo_pcm[i * 2U + 1U];
        sq_l += (uint64_t)(l * l);
        sq_r += (uint64_t)(r * r);
        mono_chunk[i] = audio_pcm_mix_mono((int16_t)l, (int16_t)r);
    }
    float rms_l = sqrtf((float)sq_l / (float)frames);
    float rms_r = sqrtf((float)sq_r / (float)frames);
    float max_ch = (rms_l > rms_r) ? rms_l : rms_r;
    float min_ch = (rms_l < rms_r) ? rms_l : rms_r;
    float combined = 0.5f * (rms_l + rms_r);
    if (max_ch > 1.0f && (min_ch / max_ch) < 0.25f) combined *= 0.5f;
    process_mono_vad(mono_chunk, frames, combined);
}

static void task_audio_io(void *arg)
{
    (void)arg;
    int32_t raw_i2s[AUDIO_CHUNK_FRAMES * 2U];
    int16_t stereo_pcm[AUDIO_CHUNK_FRAMES * 2U];
    voice_cmd_id_t pending_cmd = VOICE_CMD_NONE;

    while (1) {
        while (xQueueReceive(s_rx.cmd_queue, &pending_cmd, 0) == pdTRUE) {
            if (pending_cmd != VOICE_CMD_NONE && s_rx.cmd_cb != NULL) {
                s_rx.cmd_cb(pending_cmd);
            }
        }
        size_t bytes_read = 0;
        esp_err_t ret = i2s_channel_read(audio_engine_get_rx_chan(), raw_i2s, sizeof(raw_i2s),
                                         &bytes_read, pdMS_TO_TICKS(50));
        if (ret == ESP_OK && bytes_read == sizeof(raw_i2s)) {
            for (size_t i = 0; i < AUDIO_CHUNK_FRAMES * 2U; i++)
                stereo_pcm[i] = audio_pcm_extract_inmp441(raw_i2s[i]);
            if (s_rx.pcm_tap_cb != NULL) s_rx.pcm_tap_cb(stereo_pcm, AUDIO_CHUNK_FRAMES);
            if (!s_rx.afe_mono_active)
                process_dual_mic_fallback(stereo_pcm, AUDIO_CHUNK_FRAMES);
        }
    }
}

esp_err_t audio_engine_init(voice_cmd_callback_t cb)
{
    if (s_rx.initialized) {
        s_rx.cmd_cb = cb;
        return ESP_OK;
    }
    s_rx.cmd_cb = cb;
    s_rx.noise_floor_rms = 120.0f;

    esp_err_t err = aec_ref_init();
    if (err != ESP_OK) return err;
    err = audio_tx_ctrl_init();
    if (err != ESP_OK) return err;

    s_rx.buf_mutex = xSemaphoreCreateMutex();
    s_rx.vad_mutex = xSemaphoreCreateMutex();
    s_rx.cmd_queue = xQueueCreate(16, sizeof(voice_cmd_id_t));
    if (!s_rx.buf_mutex || !s_rx.vad_mutex || !s_rx.cmd_queue) return ESP_ERR_NO_MEM;

    s_rx.psram_rec_buf = (int16_t *)heap_caps_malloc(AUDIO_PSRAM_BUF_BYTES,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_rx.psram_rec_buf) return ESP_ERR_NO_MEM;
    s_rx.rec_max_samples = AUDIO_PSRAM_BUF_BYTES / sizeof(int16_t);

    err = audio_preroll_init(500U);
    if (err != ESP_OK) return err;
    err = voice_chat_init();
    if (err != ESP_OK) return err;
    (void)local_recorder_init(); /* 失敗僅停用錄音，不阻擋音訊引擎 */
    err = audio_i2s_init();
    if (err != ESP_OK) return err;

    s_rx.initialized = true;
    ESP_LOGI(TAG, "audio_engine 初始化完成 (16kHz 1-Ch PSRAM 緩衝已就緒)");
    return ESP_OK;
}

esp_err_t audio_engine_start_task(void)
{
    if (!s_rx.initialized) return ESP_ERR_INVALID_STATE;
    if (s_rx.io_task == NULL) {
        if (xTaskCreatePinnedToCore(task_audio_io, "task_audio_io", 4096,
                                    NULL, 6, &s_rx.io_task, 1) != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    }
    return audio_tx_ctrl_start_task();
}

void audio_engine_inject_cmd(voice_cmd_id_t cmd)
{
    if (!s_rx.cmd_queue || cmd == VOICE_CMD_NONE) return;
    if (xPortInIsrContext()) {
        BaseType_t woken = pdFALSE;
        xQueueSendFromISR(s_rx.cmd_queue, &cmd, &woken);
        portYIELD_FROM_ISR(woken);
    } else {
        xQueueSend(s_rx.cmd_queue, &cmd, 0);
    }
}

void audio_engine_register_event_cb(audio_event_callback_t cb) { s_rx.event_cb = cb; }
void audio_engine_register_pcm_tap(audio_pcm_tap_cb_t tap_cb) { s_rx.pcm_tap_cb = tap_cb; }

esp_err_t audio_engine_get_recorded_pcm(const int16_t **out_pcm, size_t *out_bytes)
{
    if (!out_pcm || !out_bytes || !s_rx.psram_rec_buf) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_rx.buf_mutex, portMAX_DELAY);
    *out_pcm = s_rx.psram_rec_buf;
    *out_bytes = s_rx.rec_write_samples * sizeof(int16_t);
    xSemaphoreGive(s_rx.buf_mutex);
    return ESP_OK;
}