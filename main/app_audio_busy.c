/* Single audio-busy state machine owner (CODE_REVIEW 2026-12-12).
 * One owner kind + generation (audio_busy_core.h), spinlock-guarded
 * because claims arrive from httpd/net/sensor/TX tasks. Music/file
 * owners reconcile against the engine so natural end-of-track clears
 * busy; warning beeps claim only from IDLE (never interrupt TTS) and
 * their finished event never opens the listening window; stale
 * finished events from replaced clips are ignored by generation. */
#include "app_bridges.h"
#include "audio_busy_core.h"
#include "voice_chat.h"
#include "oled_ui.h"
#include "freertos/FreeRTOS.h"
#include "esp_log.h"

static const char *TAG = "app_busy";
static audio_busy_t s_busy = {AUDIO_BUSY_IDLE, 0, 0};
static portMUX_TYPE s_busy_lock = portMUX_INITIALIZER_UNLOCKED;

uint32_t app_busy_claim(audio_busy_kind_t kind, bool preempt)
{
    taskENTER_CRITICAL(&s_busy_lock);
    uint32_t gen = audio_busy_claim(&s_busy, kind, preempt);
    taskEXIT_CRITICAL(&s_busy_lock);
    return gen;
}

bool app_busy_finish(uint32_t gen)
{
    taskENTER_CRITICAL(&s_busy_lock);
    bool cleared = audio_busy_finish(&s_busy, gen);
    taskEXIT_CRITICAL(&s_busy_lock);
    return cleared;
}

void app_busy_stop(void)
{
    taskENTER_CRITICAL(&s_busy_lock);
    audio_busy_stop(&s_busy);
    taskEXIT_CRITICAL(&s_busy_lock);
}

audio_busy_kind_t app_busy_kind_reconciled(void)
{
    bool playing = audio_engine_is_playing();
    taskENTER_CRITICAL(&s_busy_lock);
    (void)audio_busy_reconcile(&s_busy, playing);
    audio_busy_kind_t kind = s_busy.kind;
    taskEXIT_CRITICAL(&s_busy_lock);
    return kind;
}

bool app_voice_is_audio_busy(void *ctx)
{
    (void)ctx;
    return app_busy_kind_reconciled() != AUDIO_BUSY_IDLE;
}

void app_voice_on_tts_finished_gen(audio_tts_finish_t result, uint32_t gen)
{
    taskENTER_CRITICAL(&s_busy_lock);
    audio_busy_kind_t kind = s_busy.kind;
    bool cleared = audio_busy_finish(&s_busy, gen);
    taskEXIT_CRITICAL(&s_busy_lock);
    if (!cleared) {
        /* Stale event from a replaced/aborted older clip: it must not
         * clear the current owner or its listening window. */
        ESP_LOGI(TAG, "stale tts finished ignored (gen=%lu)",
                 (unsigned long)gen);
        return;
    }
    ESP_LOGI(TAG, "TTS finished (%d kind=%d)", (int)result, (int)kind);
    if (kind == AUDIO_BUSY_BEEP) {
        return; /* warning beep: never opens the listening window */
    }
    oled_ui_set_voice_icon(XIAOZHI_ICON_IDLE); /* T-04-05 */
    /* T-03-05：僅正常播畢開 5 秒窗；打斷/取代/錯誤不開窗並取消舊窗 */
    if (result == AUDIO_TTS_FINISHED_COMPLETED) {
        voice_chat_on_tts_finished();
    } else {
        voice_chat_cancel();
    }
}

/* Warning beep entry (G-08): claimed only from IDLE, so it can never
 * interrupt TTS/music; returns false when busy so the caller defers
 * without consuming the cooldown. */
bool app_voice_play_beep(const uint8_t *wav, size_t len)
{
    uint32_t gen = app_busy_claim(AUDIO_BUSY_BEEP, false);
    if (gen == 0) return false;
    esp_err_t err = audio_engine_play_tts_mem_tagged(wav, len,
                                                     "audio/wav", gen);
    if (err != ESP_OK) {
        (void)app_busy_finish(gen);
        return false;
    }
    return true;
}
