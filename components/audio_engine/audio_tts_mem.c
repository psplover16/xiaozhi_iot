/* G-07：TTS PSRAM 直接播放入口。
 * 雲端回覆（<=256KB）複製進自有 PSRAM buffer 後交 Core 1 TX 任務
 * in-memory decode 播放，全程不寫 SD（SD cache 僅可選、非必要條件，
 * 本路徑不使用）；無 SD / SD 拔除不影響播放。呼叫端 buffer 在本函式
 * 回傳後即可釋放（ownership 轉移至播放佇列，播畢/打斷/被取代時釋放）。
 * content type 依 audio_tts_core.h 分派：未知/缺失/magic 不符同步拒絕，
 * 不假設 audio/mpeg、不誤播、不發 finished。接受播放（ESP_OK）者保證
 * 恰發一次 finished 事件（completed/aborted/replaced/error），供
 * T-03-05 進入 5 秒 listening window（僅 completed 時）。 */
#include "audio_engine.h"
#include "audio_engine_priv.h"
#include "audio_tts_core.h"
#include "sd_media.h"

#include <string.h>
#include <stdatomic.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "audio_tts_mem";

_Static_assert(AUDIO_TTS_FMT_WAV == AUDIO_FMT_WAV &&
               AUDIO_TTS_FMT_MP3 == AUDIO_FMT_MP3,
               "tts core format codes must match sd_media audio_format_t");

static audio_tts_finished_cb_t     s_finished_cb = NULL;
static audio_tts_finished_gen_cb_t s_finished_gen_cb = NULL;
static _Atomic uint32_t            s_auto_gen = 0x80000000U;
static SemaphoreHandle_t       s_submit_mutex = NULL;

void audio_engine_register_tts_finished_cb(audio_tts_finished_cb_t cb)
{
    s_finished_cb = cb;
}

void audio_engine_register_tts_finished_gen_cb(
    audio_tts_finished_gen_cb_t cb)
{
    s_finished_gen_cb = cb;
}

/* TX 任務（Core 1）呼叫；cb 內不得阻塞或回呼 play_tts_mem。 */
void audio_tts_mem_notify_finished(audio_tts_finish_t result, uint32_t gen)
{
    ESP_LOGI(TAG, "tts finished: %d gen=%lu", (int)result,
             (unsigned long)gen);
    if (s_finished_gen_cb != NULL) {
        s_finished_gen_cb(result, gen);
    } else if (s_finished_cb != NULL) {
        s_finished_cb(result);
    }
}

esp_err_t audio_engine_play_tts_mem(const uint8_t *data, size_t len,
                                    const char *content_type)
{
    uint32_t gen = atomic_fetch_add(&s_auto_gen, 1U);
    return audio_engine_play_tts_mem_tagged(data, len, content_type, gen);
}

esp_err_t audio_engine_play_tts_mem_tagged(const uint8_t *data, size_t len,
                                           const char *content_type,
                                           uint32_t gen)
{
    int fmt = AUDIO_TTS_FMT_UNKNOWN;
    switch (audio_tts_validate(data, len, content_type, &fmt)) {
        case AUDIO_TTS_OK: break;
        case AUDIO_TTS_ERR_ARG: return ESP_ERR_INVALID_ARG;
        case AUDIO_TTS_ERR_TOO_LARGE:
            ESP_LOGW(TAG, "tts %u bytes exceeds 256KB cap, rejected",
                     (unsigned)len);
            return ESP_ERR_INVALID_SIZE;
        case AUDIO_TTS_ERR_UNSUPPORTED:
            ESP_LOGW(TAG, "unsupported tts content-type '%s', not playing",
                     content_type != NULL ? content_type : "(null)");
            return ESP_ERR_NOT_SUPPORTED;
        case AUDIO_TTS_ERR_MISMATCH:
        default:
            ESP_LOGW(TAG, "tts magic mismatch for '%s', not playing",
                     content_type != NULL ? content_type : "(null)");
            return ESP_ERR_NOT_SUPPORTED;
    }
    if (s_submit_mutex == NULL) {
        s_submit_mutex = xSemaphoreCreateMutex();
        if (s_submit_mutex == NULL) return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_submit_mutex, portMAX_DELAY);
    uint8_t *copy = (uint8_t *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM |
                                                     MALLOC_CAP_8BIT);
    if (copy == NULL) {
        xSemaphoreGive(s_submit_mutex);
        return ESP_ERR_NO_MEM;
    }
    memcpy(copy, data, len);
    /* 新 TTS 到達：先打斷現播（音樂/舊 TTS），佇列中未播者由 queue
     * 以 REPLACED 釋放並發 finished，保證不洩漏、只播最新一輪。 */
    if (sd_media_is_playing() || audio_tx_ctrl_is_busy())
        (void)audio_engine_stop_playback();
    esp_err_t err = audio_tx_ctrl_queue_tts_mem(copy, len, fmt, gen);
    if (err != ESP_OK) heap_caps_free(copy);
    xSemaphoreGive(s_submit_mutex);
    return err;
}
