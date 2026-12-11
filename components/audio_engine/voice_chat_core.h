/* T-03-05 多輪對話 5 秒 listening window 純狀態機（無 ESP 相依，供 host 測試）。
 * TTS 播畢（COMPLETED）進入 LISTENING_WINDOW 並倒數 5000ms，期間 VAD
 * 能量閾值提高 20% 防環境噪音誤觸；窗內偵測到語音即消費視窗直接進入
 * 辨識（免喚醒詞）；倒數歸零靜默回 IDLE。ABORTED/REPLACED/ERROR 不開窗
 * （打斷代表使用者已介入、取代代表新 TTS 播放中），由呼叫端過濾。 */
#ifndef VOICE_CHAT_CORE_H
#define VOICE_CHAT_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "voice_chat.h"

#define VOICE_CHAT_VAD_NORMAL_PCT   100U

typedef struct {
    voice_chat_state_t state;
    uint32_t           remaining_ms;
} voice_chat_core_t;

static inline void voice_chat_core_init(voice_chat_core_t *core)
{
    if (core == NULL) return;
    core->state = CHAT_STATE_IDLE;
    core->remaining_ms = 0U;
}

/* TTS 正常播畢：開窗並重置倒數（重入時重新計時，不累加）。 */
static inline void voice_chat_core_on_tts_finished(voice_chat_core_t *core)
{
    if (core == NULL) return;
    core->state = CHAT_STATE_LISTENING_WINDOW;
    core->remaining_ms = VOICE_CHAT_WINDOW_MS;
}

/* 推進 elapsed_ms；回傳 true 表示本次 tick 剛好逾時回 IDLE。 */
static inline bool voice_chat_core_tick(voice_chat_core_t *core,
                                        uint32_t elapsed_ms)
{
    if (core == NULL || core->state != CHAT_STATE_LISTENING_WINDOW)
        return false;
    if (elapsed_ms >= core->remaining_ms) {
        core->state = CHAT_STATE_IDLE;
        core->remaining_ms = 0U;
        return true;
    }
    core->remaining_ms -= elapsed_ms;
    return false;
}

/* 窗內語音開始：消費視窗（回 IDLE、閾值恢復），回傳是否在窗內觸發。 */
static inline bool voice_chat_core_on_speech_start(voice_chat_core_t *core)
{
    if (core == NULL || core->state != CHAT_STATE_LISTENING_WINDOW)
        return false;
    core->state = CHAT_STATE_IDLE;
    core->remaining_ms = 0U;
    return true;
}

/* 新 TTS/音樂/打斷等外部事件取消視窗（不觸發逾時語意）。 */
static inline void voice_chat_core_cancel(voice_chat_core_t *core)
{
    if (core == NULL) return;
    core->state = CHAT_STATE_IDLE;
    core->remaining_ms = 0U;
}

static inline uint32_t voice_chat_core_vad_scale_pct(
    const voice_chat_core_t *core)
{
    if (core != NULL && core->state == CHAT_STATE_LISTENING_WINDOW)
        return VOICE_CHAT_VAD_SCALE_PCT;
    return VOICE_CHAT_VAD_NORMAL_PCT;
}

#endif /* VOICE_CHAT_CORE_H */
