/* SD MP3 播放（自 sd_media.c 拆出，G-05/G-11 單檔 <=300 行）。 */
#include "sd_media_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_SIMD
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"

extern void __attribute__((weak)) audio_engine_apply_volume_pcm(int16_t *pcm, size_t sample_count);

static size_t mp3_sd_on_read(void *pUserData, void *pBufferOut, size_t bytesToRead)
{
    FILE *fp = (FILE *)pUserData;
    if (fp == NULL || pBufferOut == NULL || bytesToRead == 0U) {
        return 0U;
    }
    if (!sd_media_lock()) {
        return 0U;
    }
    size_t n = fread(pBufferOut, 1, bytesToRead, fp);
    sd_media_unlock();
    return n;
}

static drmp3_bool32 mp3_sd_on_seek(void *pUserData, int offset, drmp3_seek_origin origin)
{
    FILE *fp = (FILE *)pUserData;
    if (fp == NULL) {
        return DRMP3_FALSE;
    }
    int whence = SEEK_SET;
    if (origin == DRMP3_SEEK_CUR) {
        whence = SEEK_CUR;
    } else if (origin == DRMP3_SEEK_END) {
        whence = SEEK_END;
    }
    if (!sd_media_lock()) {
        return DRMP3_FALSE;
    }
    int res = fseek(fp, (long)offset, whence);
    sd_media_unlock();
    return (res == 0) ? DRMP3_TRUE : DRMP3_FALSE;
}

static drmp3_bool32 mp3_sd_on_tell(void *pUserData, drmp3_int64 *pCursor)
{
    FILE *fp = (FILE *)pUserData;
    if (fp == NULL || pCursor == NULL) {
        return DRMP3_FALSE;
    }
    if (!sd_media_lock()) {
        return DRMP3_FALSE;
    }
    long pos = ftell(fp);
    sd_media_unlock();
    if (pos < 0L) {
        return DRMP3_FALSE;
    }
    *pCursor = (drmp3_int64)pos;
    return DRMP3_TRUE;
}

esp_err_t sd_media_play_mp3_file(const char *filepath)
{
    if (!sd_media_lock()) {
        return ESP_ERR_TIMEOUT;
    }
    FILE *fp = fopen(filepath, "rb");
    sd_media_unlock();

    if (fp == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    drmp3 *mp3 = (drmp3 *)heap_caps_malloc(sizeof(drmp3), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (mp3 == NULL) {
        mp3 = (drmp3 *)malloc(sizeof(drmp3));
    }
    if (mp3 == NULL) {
        if (sd_media_lock()) {
            fclose(fp);
            sd_media_unlock();
        }
        return ESP_ERR_NO_MEM;
    }

    if (!drmp3_init(mp3, mp3_sd_on_read, mp3_sd_on_seek, mp3_sd_on_tell, NULL, fp, NULL)) {
        free(mp3);
        if (sd_media_lock()) {
            fclose(fp);
            sd_media_unlock();
        }
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t sample_rate = mp3->sampleRate;
    uint32_t channels    = mp3->channels;
    if (sample_rate == 0U || (channels != 1U && channels != 2U)) {
        drmp3_uninit(mp3);
        free(mp3);
        if (sd_media_lock()) {
            fclose(fp);
            sd_media_unlock();
        }
        return ESP_ERR_NOT_SUPPORTED;
    }

    i2s_chan_handle_t tx_chan = NULL;
    esp_err_t err = sd_media_acquire_i2s_tx(sample_rate, &tx_chan);
    if (err != ESP_OK) {
        drmp3_uninit(mp3);
        free(mp3);
        if (sd_media_lock()) {
            fclose(fp);
            sd_media_unlock();
        }
        return err;
    }

    int16_t *pcm_buf = (int16_t *)heap_caps_malloc(SD_AUDIO_CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pcm_buf == NULL) {
        pcm_buf = (int16_t *)malloc(SD_AUDIO_CHUNK_BYTES);
    }
    if (pcm_buf == NULL) {
        (void)i2s_channel_disable(tx_chan);
        drmp3_uninit(mp3);
        free(mp3);
        if (sd_media_lock()) {
            fclose(fp);
            sd_media_unlock();
        }
        return ESP_ERR_NO_MEM;
    }

    // 每次最多讀取 1024 幀立體聲（1024 * 2 * 2B = 4096B），確保單次持有 SD 鎖資料量 <= 4096B
    const drmp3_uint64 frames_per_chunk = SD_AUDIO_CHUNK_BYTES / (2U * sizeof(int16_t));

    while (!g_sd_ctx.stop_requested) {
        drmp3_uint64 frames_read = drmp3_read_pcm_frames_s16(mp3, frames_per_chunk, pcm_buf);
        if (frames_read == 0ULL) {
            break;
        }

        if (channels == 1U) {
            for (drmp3_uint64 i = frames_read; i > 0ULL; i--) {
                int16_t s = pcm_buf[i - 1ULL];
                pcm_buf[(i - 1ULL) * 2ULL]       = s;
                pcm_buf[(i - 1ULL) * 2ULL + 1ULL] = s;
            }
        }

        size_t tx_bytes = (size_t)frames_read * 2U * sizeof(int16_t);
        if (audio_engine_apply_volume_pcm != NULL) {
          audio_engine_apply_volume_pcm(pcm_buf, tx_bytes / sizeof(int16_t));
        }
        size_t bytes_written = 0U;
        err = i2s_channel_write(tx_chan, pcm_buf, tx_bytes, &bytes_written, pdMS_TO_TICKS(500));
        if (err != ESP_OK) {
            break;
        }
    }

    (void)i2s_channel_disable(tx_chan);
    free(pcm_buf);
    drmp3_uninit(mp3);
    free(mp3);

    if (sd_media_lock()) {
        fclose(fp);
        sd_media_unlock();
    }

    return err;
}

// -----------------------------------------------------------------------------
// 公開 API 實作
// -----------------------------------------------------------------------------
