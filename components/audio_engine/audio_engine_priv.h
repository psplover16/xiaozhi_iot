#ifndef AUDIO_ENGINE_PRIV_H
#define AUDIO_ENGINE_PRIV_H

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2s_std.h"
#include "audio_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 建立標準化 I2S RX/TX 雙通道並註冊 board 共用 handle (T-03-01) */
esp_err_t audio_i2s_init(void);

/** disable TX 通道停 DMA 並清殘留（auto_clear 送零），供 barge-in 使用 */
esp_err_t audio_i2s_tx_disable_flush(void);

/** 初始化 TX 播放控制子模組（互斥鎖、完成信號量與預設增益） */
esp_err_t audio_tx_ctrl_init(void);

/** 啟動釘選於 Core 1 的 TX 播放任務 */
esp_err_t audio_tx_ctrl_start_task(void);

/** TTS 片段拼接查詢/清除 abort（barge-in 設定，audio_tts_speak.c 使用） */
bool audio_tx_ctrl_tts_aborted(void);
void audio_tx_ctrl_clear_tts_abort(void);

/** G-07：佇列 PSRAM TTS buffer（fmt=sd_media audio_format_t 值）；
 * ESP_OK 時 ownership 轉移至 TX 任務，播畢/打斷/取代後釋放並發 finished。 */
esp_err_t audio_tx_ctrl_queue_tts_mem(uint8_t *buf, size_t len, int fmt,
                                      uint32_t gen);
bool audio_tx_ctrl_is_busy(void);
void audio_tts_mem_notify_finished(audio_tts_finish_t result,
                                   uint32_t gen);

/** 接收 ESP-AFE 降噪、回音消除與 AGC 增益後的 16-bit 單聲道 PCM 進行 VAD 與 PSRAM 錄音 */
void audio_engine_push_afe_mono(const int16_t *mono_pcm, size_t sample_count);

/** T-03-05：啟動 100ms tick timer（audio_engine_init 呼叫） */
esp_err_t voice_chat_init(void);
/** 窗內 VAD 閾值倍率（1.2/1.0）；語音開始時消費視窗回是否窗內觸發 */
float voice_chat_vad_threshold_scale(void);
bool voice_chat_on_speech_start(void);

/** T-03-06：本地錄音初始化（失敗僅停用錄音）與 mono PCM 非阻塞餵入 */
esp_err_t local_recorder_init(void);
void local_recorder_push_mono(const int16_t *samples, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_ENGINE_PRIV_H */