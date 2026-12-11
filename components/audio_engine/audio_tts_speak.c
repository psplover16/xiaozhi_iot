/* TTS 數字/環境語音片段拼接（自 audio_tx_ctrl.c 依 G-11 拆出，T-03-03）。
 * 片段為 SD 上既有 WAV；barge-in 後 tts_abort 使後續片段立即中止。 */
#include "audio_engine.h"
#include "audio_engine_priv.h"
#include "sd_media.h"

#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#define AUDIO_PATH_MAX_LEN 128U
#define TTS_DIR_PREFIX     "/sdcard/tts"

static esp_err_t play_tts_clip(const char *clip_name)
{
    if (audio_tx_ctrl_tts_aborted()) return ESP_ERR_INVALID_STATE;
    char path[AUDIO_PATH_MAX_LEN];
    snprintf(path, sizeof(path), "%s/%s.wav", TTS_DIR_PREFIX, clip_name);
    return audio_engine_play_file_sync(path, 3000U);
}

static esp_err_t speak_int_0_to_100(int val)
{
    char digit_buf[8];
    if (val < 0) {
        esp_err_t e = play_tts_clip("minus");
        if (e != ESP_OK) return e;
        val = -val;
    }
    if (val >= 100) {
        esp_err_t e = play_tts_clip("1");
        if (e != ESP_OK) return e;
        return play_tts_clip("100");
    }
    if (val < 10) {
        snprintf(digit_buf, sizeof(digit_buf), "%d", val);
        return play_tts_clip(digit_buf);
    }
    int tens = val / 10;
    int ones = val % 10;
    if (tens > 1) {
        snprintf(digit_buf, sizeof(digit_buf), "%d", tens);
        esp_err_t e = play_tts_clip(digit_buf);
        if (e != ESP_OK) return e;
    }
    esp_err_t e = play_tts_clip("10");
    if (e != ESP_OK) return e;
    if (ones > 0) {
        snprintf(digit_buf, sizeof(digit_buf), "%d", ones);
        return play_tts_clip(digit_buf);
    }
    return ESP_OK;
}

esp_err_t audio_engine_speak_env_stats(const env_stats_t *stats)
{
    if (stats == NULL || stats->valid_count == 0U) return ESP_ERR_INVALID_ARG;
    if (!sd_media_is_mounted()) return ESP_ERR_INVALID_STATE;

    audio_tx_ctrl_clear_tts_abort();
    int temp_x10 = (int)lroundf(stats->temp_avg * 10.0f);
    int temp_int = temp_x10 / 10;
    int temp_dec = abs(temp_x10 % 10);

    esp_err_t err = play_tts_clip("temp_is");
    if (err != ESP_OK) return err;
    err = speak_int_0_to_100(temp_int);
    if (err != ESP_OK) return err;
    if (temp_dec > 0) {
        char dec_buf[4];
        snprintf(dec_buf, sizeof(dec_buf), "%d", temp_dec);
        err = play_tts_clip("point");
        if (err != ESP_OK) return err;
        err = play_tts_clip(dec_buf);
        if (err != ESP_OK) return err;
    }
    err = play_tts_clip("deg_c");
    if (err != ESP_OK) return err;

    int humi_int = (int)lroundf(stats->humi_avg);
    if (humi_int < 0) humi_int = 0;
    if (humi_int > 100) humi_int = 100;

    err = play_tts_clip("humi_is");
    if (err != ESP_OK) return err;
    return speak_int_0_to_100(humi_int);
}