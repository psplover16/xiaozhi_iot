#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "driver/i2s_std.h"
#include "system_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VOICE_CMD_NONE = 0,
    VOICE_CMD_WIFI_ON,
    VOICE_CMD_WIFI_OFF,
    VOICE_CMD_REPORT_ENV,
    VOICE_CMD_PLAY_MUSIC,
    VOICE_CMD_STOP_MUSIC,
    /* 離線語音控制指令（舊 Phase 8 標籤，非 tasks.md 任務） */
    VOICE_CMD_WAKEUP,
    VOICE_CMD_TIME_NOW,
    VOICE_CMD_VOL_UP,
    VOICE_CMD_VOL_DOWN,
    VOICE_CMD_MUTE,
    VOICE_CMD_AP_MODE,
    VOICE_CMD_STA_MODE,
    /* T-03-06 本地獨立錄音離線指令 */
    VOICE_CMD_RECORD_START,
    VOICE_CMD_RECORD_STOP
} voice_cmd_id_t;

typedef void (*voice_cmd_callback_t)(voice_cmd_id_t cmd);

esp_err_t audio_engine_init(voice_cmd_callback_t cb);
/* T-03-01：RX=I2S0 INMP441 32-bit stereo 16kHz；TX=I2S1 Philips 16-bit
 * stereo（BCLK15/LRC16/DOUT7）。未初始化或 TX 降級時回 NULL。 */
i2s_chan_handle_t audio_engine_get_rx_chan(void);
i2s_chan_handle_t audio_engine_get_tx_chan(void);
esp_err_t audio_engine_start_task(void); // Pin to Core 1 (最高優先權)
void      audio_engine_inject_cmd(voice_cmd_id_t cmd); // 供測試或按鍵/UART 模擬觸發
esp_err_t audio_engine_speak_env_stats(const env_stats_t *stats); // 呼叫 sd_media 拼接播放數字 WAV

/* ============================================================================
 * [增量擴充介面；舊 Phase 7-8 標籤，非 tasks.md 任務]
 * ============================================================================ */

typedef enum {
    AUDIO_EVENT_SPEECH_START = 0,
    AUDIO_EVENT_SPEECH_END
} audio_event_t;

typedef void (*audio_event_callback_t)(audio_event_t event, size_t pcm_bytes);
typedef void (*audio_pcm_tap_cb_t)(const int16_t *stereo_pcm, size_t frame_count);

void      audio_engine_register_event_cb(audio_event_callback_t cb);
void      audio_engine_register_pcm_tap(audio_pcm_tap_cb_t tap_cb);
esp_err_t audio_engine_get_recorded_pcm(const int16_t **out_pcm, size_t *out_bytes);

/* MAX98357A 播放、動態取樣率重配置與軟體音量控制 */
esp_err_t audio_engine_play_file(const char *filepath);
esp_err_t audio_engine_play_file_sync(const char *filepath, uint32_t timeout_ms);
esp_err_t audio_engine_stop_playback(void);
/* G-07：TTS PSRAM 直接播放（不寫 SD、無 SD 可播）。data 複製進自有
 * PSRAM 後回傳，呼叫端可立即釋放；content_type 僅接受 WAV/MP3 mime，
 * 未知/缺失/magic 不符回 ESP_ERR_NOT_SUPPORTED 不誤播，>256KB 回
 * ESP_ERR_INVALID_SIZE。接受者恰發一次 finished（供 T-03-05）。 */
typedef enum {
    AUDIO_TTS_FINISHED_COMPLETED = 0,
    AUDIO_TTS_FINISHED_ABORTED,  /* barge-in/停止打斷 */
    AUDIO_TTS_FINISHED_REPLACED, /* 播放前被新 TTS/檔案取代 */
    AUDIO_TTS_FINISHED_ERROR     /* 解碼/I2S 錯誤 */
} audio_tts_finish_t;
typedef void (*audio_tts_finished_cb_t)(audio_tts_finish_t result);
void      audio_engine_register_tts_finished_cb(audio_tts_finished_cb_t cb);
/* Generation-tagged variant: the caller-chosen gen is echoed in the
 * finished event so stale replaced/aborted events cannot clear the
 * state of the clip that replaced them (audio_busy_core.h). When a
 * gen cb is registered it takes precedence over the plain cb. */
typedef void (*audio_tts_finished_gen_cb_t)(audio_tts_finish_t result,
                                            uint32_t gen);
void      audio_engine_register_tts_finished_gen_cb(
              audio_tts_finished_gen_cb_t cb);
esp_err_t audio_engine_play_tts_mem(const uint8_t *data, size_t len,
                                    const char *content_type);
esp_err_t audio_engine_play_tts_mem_tagged(const uint8_t *data, size_t len,
                                           const char *content_type,
                                           uint32_t gen);
/* True while TX is decoding/playing or a clip is queued (music
 * end-of-track reconciliation for the busy state machine). */
bool      audio_engine_is_playing(void);
/* T-03-03：喚醒詞/短按打斷播音，<50ms 內停 DMA 並清 FIFO（不阻塞等待） */
void      audio_engine_trigger_barge_in(void);
bool      audio_engine_is_barge_in(void);
esp_err_t audio_engine_reconfig_tx_rate(uint32_t sample_rate);
/* T-03-04：PSRAM 500ms 預錄環形緩衝（16kHz mono）。待機持續 push、
 * 喚醒/VAD 觸發時 extract 導出並清空，拼接於辨識流最前段。 */
esp_err_t audio_preroll_init(uint32_t duration_ms);
void      audio_preroll_push(const int16_t *samples, size_t count);
size_t    audio_preroll_extract(int16_t *out_buf, size_t max_count);
size_t    audio_preroll_available(void);
void      audio_preroll_clear(void);
/* T-03-02：音量單一真相 sys_config.system_volume（預設 70），
 * 調整即時生效，1 秒防抖後經 persist hook 寫回，不另建 NVS 分區。 */
typedef esp_err_t (*audio_volume_persist_cb_t)(uint8_t volume_pct);
void      audio_volume_register_persist_cb(audio_volume_persist_cb_t cb);
void      audio_volume_set(uint8_t volume_pct);
uint8_t   audio_volume_get(void);
void      audio_volume_apply_soft_clip(int16_t *samples, size_t count);
esp_err_t audio_engine_set_volume(uint8_t percent);
uint8_t   audio_engine_adjust_volume(int8_t delta_percent);
esp_err_t audio_engine_set_mute(bool mute);
void      audio_engine_apply_volume_pcm(int16_t *pcm, size_t sample_count);

#ifdef __cplusplus
}
#endif