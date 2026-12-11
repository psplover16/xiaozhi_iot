#pragma once

/* T-03-05：多輪對話 5 秒 listening window 狀態機公開介面。
 * TTS 正常播畢（AUDIO_TTS_FINISHED_COMPLETED）後呼叫
 * voice_chat_on_tts_finished() 開窗；窗內 VAD 閾值提高 20%，
 * 語音輸入直接進入辨識免喚醒詞；5 秒逾時靜默回 IDLE。
 * ABORTED/REPLACED/ERROR 不得開窗（由呼叫端過濾）。 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VOICE_CHAT_WINDOW_MS     5000U
#define VOICE_CHAT_VAD_SCALE_PCT 120U /* 窗內 VAD 閾值 +20% */

typedef enum {
    CHAT_STATE_IDLE = 0,
    CHAT_STATE_LISTENING_WINDOW
} voice_chat_state_t;

void               voice_chat_on_tts_finished(void);
void               voice_chat_tick_100ms(void);
void               voice_chat_cancel(void);
voice_chat_state_t voice_chat_get_state(void);
uint32_t           voice_chat_remaining_ms(void);

#ifdef __cplusplus
}
#endif
