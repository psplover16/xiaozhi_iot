/* T-03-05：小智多輪對話 5 秒動態等待視窗與超時狀態機。
 * 狀態機本體在 voice_chat_core.h（純函式）；本檔負責執行緒安全包裝與
 * esp_timer 100ms 週期 tick。tick 任務為 esp_timer 任務（Core 0），
 * on_tts_finished 來自 TX 播放任務（Core 1），VAD 查詢/語音開始來自
 * 音訊 IO 任務（Core 1），故以 spinlock 保護 core 狀態，臨界區極短。 */
#include "audio_engine.h"
#include "audio_engine_priv.h"
#include "voice_chat_core.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "voice_chat";

static voice_chat_core_t s_core = {CHAT_STATE_IDLE, 0U};
static portMUX_TYPE      s_mux  = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_tick_timer = NULL;

static void voice_chat_timer_cb(void *arg)
{
    (void)arg;
    voice_chat_tick_100ms();
}

esp_err_t voice_chat_init(void)
{
    if (s_tick_timer != NULL) return ESP_OK;
    const esp_timer_create_args_t args = {
        .callback = voice_chat_timer_cb,
        .name = "voice_chat",
    };
    esp_err_t err = esp_timer_create(&args, &s_tick_timer);
    if (err != ESP_OK) return err;
    /* 常駐 100ms tick：IDLE 時 core_tick 為 no-op，負載可忽略；
     * 避免在 timer callback 內 start/stop 自身的競態。 */
    return esp_timer_start_periodic(s_tick_timer, 100000ULL);
}

void voice_chat_on_tts_finished(void)
{
    taskENTER_CRITICAL(&s_mux);
    voice_chat_core_on_tts_finished(&s_core);
    taskEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "TTS 播畢，進入 %ums listening window（VAD 閾值 +%u%%）",
             (unsigned)VOICE_CHAT_WINDOW_MS,
             (unsigned)(VOICE_CHAT_VAD_SCALE_PCT - VOICE_CHAT_VAD_NORMAL_PCT));
}

void voice_chat_tick_100ms(void)
{
    taskENTER_CRITICAL(&s_mux);
    bool expired = voice_chat_core_tick(&s_core, 100U);
    taskEXIT_CRITICAL(&s_mux);
    if (expired)
        ESP_LOGI(TAG, "listening window 逾時，靜默回 IDLE");
}

void voice_chat_cancel(void)
{
    taskENTER_CRITICAL(&s_mux);
    voice_chat_core_cancel(&s_core);
    taskEXIT_CRITICAL(&s_mux);
}

voice_chat_state_t voice_chat_get_state(void)
{
    taskENTER_CRITICAL(&s_mux);
    voice_chat_state_t state = s_core.state;
    taskEXIT_CRITICAL(&s_mux);
    return state;
}

uint32_t voice_chat_remaining_ms(void)
{
    taskENTER_CRITICAL(&s_mux);
    uint32_t remaining = s_core.remaining_ms;
    taskEXIT_CRITICAL(&s_mux);
    return remaining;
}

/* audio_engine VAD 查詢：窗內回 1.2，其餘 1.0。 */
float voice_chat_vad_threshold_scale(void)
{
    taskENTER_CRITICAL(&s_mux);
    uint32_t pct = voice_chat_core_vad_scale_pct(&s_core);
    taskEXIT_CRITICAL(&s_mux);
    return (float)pct / 100.0f;
}

/* VAD 語音開始時呼叫：窗內觸發代表免喚醒追問，消費視窗。 */
bool voice_chat_on_speech_start(void)
{
    taskENTER_CRITICAL(&s_mux);
    bool in_window = voice_chat_core_on_speech_start(&s_core);
    taskEXIT_CRITICAL(&s_mux);
    if (in_window)
        ESP_LOGI(TAG, "窗內追問觸發，直接進入辨識（免喚醒詞）");
    return in_window;
}
