#include "app_bridges.h"
#include "sr_engine.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "board_bsp.h"
#include "sd_media.h"
#include "oled_ui.h"
#include "audio_engine.h"
#include "voice_chat.h"
#include "audio_busy_core.h"
#include "local_recorder.h"
#include "net_manager.h"
static const char *TAG = "app_voice";
#define SD_WAKE_WAV_PATH        "/sdcard/tts_offline/wake.wav"
#define SD_DEFAULT_MUSIC_MP3    "/sdcard/music/daoxiang.mp3"
#define SD_DEFAULT_MUSIC_WAV    "/sdcard/music/daoxiang.wav"
#define AUDIO_RX_SAMPLE_RATE_HZ 16000U
static atomic_bool   s_is_muted = false;
static portMUX_TYPE  s_err_spinlock     = portMUX_INITIALIZER_UNLOCKED;
static uint32_t      s_err_seq          = 0U;
static char          s_last_err[64]     = {0};
static void record_async_error(const char *msg)
{
    if (msg == NULL) {
        return;
    }
    taskENTER_CRITICAL(&s_err_spinlock);
    s_err_seq++;
    strncpy(s_last_err, msg, sizeof(s_last_err) - 1U);
    s_last_err[sizeof(s_last_err) - 1U] = '\0';
    taskEXIT_CRITICAL(&s_err_spinlock);
    ESP_LOGW(TAG, "非同步控制錯誤 (#%lu): %s", (unsigned long)s_err_seq, msg);
}
/* Audio/err slice of the status snapshot; sensor/live slice is filled
 * by app_status.c (T-05-05 split, this file was near the 300-line cap). */
void app_voice_fill_audio_status(sys_status_snapshot_t *out_status)
{
    if (out_status == NULL) return;
    out_status->volume_pct       = audio_engine_adjust_volume(0);
    out_status->is_muted         = atomic_load(&s_is_muted);
    out_status->is_music_playing =
        app_busy_kind_reconciled() == AUDIO_BUSY_MUSIC;
    out_status->is_audio_busy    = app_voice_is_audio_busy(NULL);
    taskENTER_CRITICAL(&s_err_spinlock);
    out_status->err_seq = s_err_seq;
    memcpy(out_status->last_err, s_last_err, sizeof(out_status->last_err));
    taskEXIT_CRITICAL(&s_err_spinlock);
}
esp_err_t app_voice_exec_ctrl_cmd(ctrl_cmd_id_t cmd, void *ctx)
{
    (void)ctx;
    voice_cmd_id_t mapped = VOICE_CMD_NONE;
    switch (cmd) {
        case CTRL_CMD_VOL_UP:
            mapped = VOICE_CMD_VOL_UP;
            break;
        case CTRL_CMD_VOL_DOWN:
            mapped = VOICE_CMD_VOL_DOWN;
            break;
        case CTRL_CMD_MUTE_TOGGLE:
            mapped = VOICE_CMD_MUTE;
            break;
        case CTRL_CMD_MUSIC_TOGGLE:
            mapped = app_busy_kind_reconciled() == AUDIO_BUSY_MUSIC
                         ? VOICE_CMD_STOP_MUSIC
                         : VOICE_CMD_PLAY_MUSIC;
            break;
        case CTRL_CMD_SPEAK_ENV:
            mapped = VOICE_CMD_REPORT_ENV;
            break;
        default:
            return ESP_ERR_INVALID_ARG;
    }
    audio_engine_inject_cmd(mapped);
    return ESP_OK;
}
void app_voice_on_audio_event(audio_event_t event, size_t pcm_bytes)
{
    if (event != AUDIO_EVENT_SPEECH_END || pcm_bytes == 0U) {
        return;
    }
    const int16_t *pcm_ptr = NULL;
    size_t actual_bytes = 0U;
    if (audio_engine_get_recorded_pcm(&pcm_ptr, &actual_bytes) == ESP_OK &&
        pcm_ptr != NULL && actual_bytes > 0U) {
        esp_err_t err = net_manager_submit_speech(pcm_ptr, actual_bytes,
                                                  AUDIO_RX_SAMPLE_RATE_HZ);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "投遞語音至 Core 0 失敗: %s", esp_err_to_name(err));
        }
    }
}
/* G-07：TTS 直接 PSRAM 播放，不寫 SD cache、無 SD 可播。
 * finished 事件清除 speaking 並供 T-03-05 listening window 串接。 */
esp_err_t app_voice_on_tts_ready(const uint8_t *audio_data, size_t audio_len,
                                 const char *content_type, void *ctx)
{
    (void)ctx;
    voice_chat_cancel(); /* 新 TTS 到達，舊 listening window 作廢 */
    uint32_t gen = app_busy_claim(AUDIO_BUSY_TTS, true); /* preempts music/beep */
    oled_ui_set_voice_icon(XIAOZHI_ICON_SPEAKING); /* T-04-05 */
    esp_err_t err = audio_engine_play_tts_mem_tagged(audio_data, audio_len,
                                                     content_type, gen);
    if (err != ESP_OK) {
        (void)app_busy_finish(gen);
        oled_ui_set_voice_icon(XIAOZHI_ICON_IDLE);
        record_async_error("雲端語音播放失敗（格式/大小不符）");
    }
    return err;
}

esp_err_t app_voice_on_play_file(const char *filepath, void *ctx)
{
    (void)ctx;
    if (filepath == NULL || filepath[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t gen = app_busy_claim(AUDIO_BUSY_FILE, true);
    esp_err_t err = audio_engine_play_file(filepath);
    if (err != ESP_OK) (void)app_busy_finish(gen);
    /* async: busy clears by reconcile at natural end-of-file */
    return err;
}

static void play_default_local_music(void)
{
    if (!sd_media_is_mounted()) {
        record_async_error("SD 卡未掛載，無法播放音樂");
        return;
    }

    const char *music_path = NULL;
    struct stat st;
    if (stat(SD_DEFAULT_MUSIC_MP3, &st) == 0) {
        music_path = SD_DEFAULT_MUSIC_MP3;
    } else if (stat(SD_DEFAULT_MUSIC_WAV, &st) == 0) {
        music_path = SD_DEFAULT_MUSIC_WAV;
    } else {
        record_async_error("SD 卡找不到預設音樂檔");
        return;
    }
    if (app_voice_is_audio_busy(NULL)) {
        (void)audio_engine_stop_playback();
    }
    uint32_t gen = app_busy_claim(AUDIO_BUSY_MUSIC, true);
    if (audio_engine_play_file(music_path) != ESP_OK) {
        (void)app_busy_finish(gen);
        record_async_error("音樂解碼器啟動失敗");
    } /* else busy until reconcile sees end-of-track */
}

void app_voice_on_command(voice_cmd_id_t cmd)
{
    switch (cmd) {
        case VOICE_CMD_WIFI_ON:
        case VOICE_CMD_STA_MODE:
            (void)net_manager_set_mode(NET_MODE_ONLINE);
            break;

        case VOICE_CMD_WIFI_OFF:
            (void)net_manager_set_mode(NET_MODE_OFFLINE);
            break;

        case VOICE_CMD_AP_MODE:
            (void)net_manager_set_mode(NET_MODE_WEB_CFG);
            break;

        case VOICE_CMD_REPORT_ENV: {
            if (app_busy_kind_reconciled() == AUDIO_BUSY_MUSIC) {
                (void)audio_engine_stop_playback();
            }
            env_stats_t stats = {0};
            if (!app_storage_get_latest_snapshot(NULL, &stats)) {
                record_async_error("尚無有效環境統計快照");
                break;
            }
            uint32_t gen = app_busy_claim(AUDIO_BUSY_LOCAL_SPEECH, true);
            esp_err_t err = audio_engine_speak_env_stats(&stats);
            (void)app_busy_finish(gen);
            if (err != ESP_OK) {
                record_async_error("環境語音播報失敗（請檢查 SD 卡）");
            }
            break;
        }

        case VOICE_CMD_PLAY_MUSIC:
            play_default_local_music();
            break;

        case VOICE_CMD_STOP_MUSIC:
            (void)audio_engine_stop_playback();
            app_busy_stop();
            break;

        case VOICE_CMD_WAKEUP:
            audio_engine_trigger_barge_in(); /* 先 <50ms 打斷播音再播提示音 */
            app_busy_stop(); /* barge-in invalidates the interrupted owner */
            if (sd_media_is_mounted()) {
                uint32_t gen = app_busy_claim(AUDIO_BUSY_FILE, true);
                if (audio_engine_play_file(SD_WAKE_WAV_PATH) != ESP_OK)
                    (void)app_busy_finish(gen);
            }
            break;

        case VOICE_CMD_TIME_NOW: {
            time_t now = time(NULL);
            struct tm tm_info;
            localtime_r(&now, &tm_info);
            uint32_t gen = app_busy_claim(AUDIO_BUSY_LOCAL_SPEECH, true);
            (void)sr_dispatcher_speak_time((uint8_t)tm_info.tm_hour, (uint8_t)tm_info.tm_min);
            (void)app_busy_finish(gen);
            break;
        }

        case VOICE_CMD_VOL_UP:
            (void)audio_engine_adjust_volume(10); /* 1s 防抖寫回 sys_config */
            break;

        case VOICE_CMD_VOL_DOWN:
            (void)audio_engine_adjust_volume(-10);
            break;

        case VOICE_CMD_MUTE: {
            bool next_mute = !atomic_load(&s_is_muted);
            atomic_store(&s_is_muted, next_mute);
            (void)audio_engine_set_mute(next_mute);
            break;
        }

        case VOICE_CMD_RECORD_START:
            if (local_recorder_start() != ESP_OK)
                record_async_error("開始錄音失敗（SD 未掛載/空間不足）");
            break;

        case VOICE_CMD_RECORD_STOP:
            if (local_recorder_stop() != ESP_OK)
                record_async_error("停止錄音失敗（未在錄音）");
            break;

        case VOICE_CMD_NONE:
        default:
            break;
    }
}