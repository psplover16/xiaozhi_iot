/* G-07：in-memory WAV/MP3 解碼播放（TTS PSRAM 路徑）。
 * 與 SD 檔案播放共用 I2S TX 取得、音量 hook 與 stop flag，但不碰 SD：
 * 無卡/拔卡可播。buffer 由呼叫端持有至回傳為止（本模組不釋放）。
 * stop 中斷未播完回 ESP_ERR_INVALID_STATE，供上層分辨 aborted。 */
#include "sd_media_priv.h"
#include <stdlib.h>
#include <string.h>
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define DR_MP3_NO_STDIO
#include "dr_mp3.h" /* 實作在 sd_media_mp3.c，本檔僅用宣告 */

static const char *TAG = "sd_media_mem";
extern void __attribute__((weak)) audio_engine_apply_volume_pcm(int16_t *pcm,
                                                                 size_t sample_count);

/* mono 原地擴展為 stereo 後寫 TX；pcm_buf 容量 SD_AUDIO_CHUNK_BYTES。 */
static esp_err_t write_pcm(i2s_chan_handle_t tx, int16_t *pcm_buf,
                           size_t frames, uint32_t channels)
{
    if (channels == 1U) {
        for (size_t i = frames; i > 0U; i--) {
            int16_t s = pcm_buf[i - 1U];
            pcm_buf[(i - 1U) * 2U] = s;
            pcm_buf[(i - 1U) * 2U + 1U] = s;
        }
    }
    size_t tx_bytes = frames * 2U * sizeof(int16_t);
    if (audio_engine_apply_volume_pcm != NULL)
        audio_engine_apply_volume_pcm(pcm_buf, tx_bytes / sizeof(int16_t));
    size_t written = 0U;
    return i2s_channel_write(tx, pcm_buf, tx_bytes, &written, pdMS_TO_TICKS(500));
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

typedef struct {
    uint16_t channels;
    uint32_t sample_rate;
    const uint8_t *data;
    size_t data_bytes;
} wav_mem_info_t;

static esp_err_t parse_wav_mem(const uint8_t *buf, size_t len,
                               wav_mem_info_t *out)
{
    if (len < 12U || memcmp(buf, "RIFF", 4) != 0 ||
        memcmp(buf + 8, "WAVE", 4) != 0)
        return ESP_ERR_INVALID_ARG;
    bool fmt_found = false, data_found = false;
    uint16_t audio_format = 0, bits = 0;
    memset(out, 0, sizeof(*out));
    size_t pos = 12U;
    while (pos + 8U <= len) {
        uint32_t chunk = rd_le32(buf + pos + 4U);
        size_t body = pos + 8U;
        size_t avail = (body <= len) ? (len - body) : 0U;
        if (memcmp(buf + pos, "fmt ", 4) == 0) {
            if (chunk < 16U || avail < 16U) return ESP_ERR_INVALID_SIZE;
            audio_format = (uint16_t)(buf[body] | (buf[body + 1U] << 8));
            out->channels = (uint16_t)(buf[body + 2U] | (buf[body + 3U] << 8));
            out->sample_rate = rd_le32(buf + body + 4U);
            bits = (uint16_t)(buf[body + 14U] | (buf[body + 15U] << 8));
            fmt_found = true;
        } else if (memcmp(buf + pos, "data", 4) == 0) {
            out->data = buf + body;
            out->data_bytes = (chunk < avail) ? chunk : avail; /* 截斷夾限 */
            data_found = true;
            break;
        }
        size_t advance = 8U + (size_t)chunk + (chunk & 1U);
        if (advance > len - pos) break;
        pos += advance;
    }
    if (!fmt_found || !data_found) return ESP_ERR_NOT_FOUND;
    if (audio_format != 1U || bits != 16U ||
        (out->channels != 1U && out->channels != 2U) || out->sample_rate == 0U)
        return ESP_ERR_NOT_SUPPORTED;
    return ESP_OK;
}

esp_err_t sd_media_play_wav_mem(const uint8_t *buf, size_t len)
{
    wav_mem_info_t info;
    esp_err_t err = parse_wav_mem(buf, len, &info);
    if (err != ESP_OK) return err;
    i2s_chan_handle_t tx = NULL;
    err = sd_media_acquire_i2s_tx(info.sample_rate, &tx);
    if (err != ESP_OK) return err;
    int16_t *pcm = (int16_t *)heap_caps_malloc(SD_AUDIO_CHUNK_BYTES,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pcm == NULL) {
        (void)i2s_channel_disable(tx);
        return ESP_ERR_NO_MEM;
    }
    size_t frame_bytes = (size_t)info.channels * sizeof(int16_t);
    size_t max_frames = SD_AUDIO_CHUNK_BYTES / (2U * sizeof(int16_t));
    size_t offset = 0U;
    while (offset + frame_bytes <= info.data_bytes &&
           !g_sd_ctx.stop_requested) {
        size_t frames = (info.data_bytes - offset) / frame_bytes;
        if (frames > max_frames) frames = max_frames;
        memcpy(pcm, info.data + offset, frames * frame_bytes);
        offset += frames * frame_bytes;
        err = write_pcm(tx, pcm, frames, info.channels);
        if (err != ESP_OK) break;
    }
    if (err == ESP_OK && g_sd_ctx.stop_requested &&
        offset + frame_bytes <= info.data_bytes)
        err = ESP_ERR_INVALID_STATE; /* 被打斷未播完 */
    (void)i2s_channel_disable(tx);
    heap_caps_free(pcm);
    return err;
}

esp_err_t sd_media_play_mp3_mem(const uint8_t *buf, size_t len)
{
    drmp3 *mp3 = (drmp3 *)heap_caps_malloc(sizeof(drmp3),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (mp3 == NULL) return ESP_ERR_NO_MEM;
    if (!drmp3_init_memory(mp3, buf, len, NULL)) {
        heap_caps_free(mp3);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    i2s_chan_handle_t tx = NULL;
    int16_t *pcm = NULL;
    if (mp3->sampleRate == 0U || (mp3->channels != 1U && mp3->channels != 2U)) {
        err = ESP_ERR_NOT_SUPPORTED;
    } else if ((err = sd_media_acquire_i2s_tx(mp3->sampleRate, &tx)) == ESP_OK) {
        pcm = (int16_t *)heap_caps_malloc(SD_AUDIO_CHUNK_BYTES,
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (pcm == NULL) err = ESP_ERR_NO_MEM;
    }
    const drmp3_uint64 per_chunk = SD_AUDIO_CHUNK_BYTES / (2U * sizeof(int16_t));
    bool eof = false;
    while (err == ESP_OK && !g_sd_ctx.stop_requested) {
        drmp3_uint64 frames = drmp3_read_pcm_frames_s16(mp3, per_chunk, pcm);
        if (frames == 0ULL) { eof = true; break; }
        err = write_pcm(tx, pcm, (size_t)frames, mp3->channels);
    }
    if (err == ESP_OK && !eof && g_sd_ctx.stop_requested)
        err = ESP_ERR_INVALID_STATE;
    if (tx != NULL) (void)i2s_channel_disable(tx);
    heap_caps_free(pcm);
    drmp3_uninit(mp3);
    heap_caps_free(mp3);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
        ESP_LOGW(TAG, "mp3 mem play failed: %s", esp_err_to_name(err));
    return err;
}
