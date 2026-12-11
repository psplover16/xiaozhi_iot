/* SD WAV 播放與 I2S TX 取得（自 sd_media.c 拆出，G-05/G-11 單檔 <=300 行）。 */
#include "sd_media_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "board_config.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sd_media_wav";
extern void __attribute__((weak)) audio_engine_apply_volume_pcm(int16_t *pcm, size_t sample_count);

esp_err_t sd_media_acquire_i2s_tx(uint32_t sample_rate, i2s_chan_handle_t *out_chan)
{
    if (sample_rate == 0U || out_chan == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    i2s_chan_handle_t tx_chan = board_get_i2s_tx_chan();
    if (tx_chan == NULL) {
        if (g_sd_ctx.local_tx_chan == NULL) {
            i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
            chan_cfg.auto_clear = true;
            esp_err_t err = i2s_new_channel(&chan_cfg, &g_sd_ctx.local_tx_chan, NULL);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Failed to allocate I2S TX channel: %s", esp_err_to_name(err));
                return err;
            }

            i2s_std_config_t std_cfg = {
                .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
                .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
                .gpio_cfg = {
                    .mclk = I2S_GPIO_UNUSED,
                    .bclk = (gpio_num_t)BOARD_PIN_I2S_SPK_BCLK,
                    .ws   = (gpio_num_t)BOARD_PIN_I2S_SPK_LRC,
                    .dout = (gpio_num_t)BOARD_PIN_I2S_SPK_DOUT,
                    .din  = I2S_GPIO_UNUSED,
                    .invert_flags = {
                        .mclk_inv = false,
                        .bclk_inv = false,
                        .ws_inv   = false,
                    },
                },
            };

            err = i2s_channel_init_std_mode(g_sd_ctx.local_tx_chan, &std_cfg);
            if (err != ESP_OK) {
                i2s_del_channel(g_sd_ctx.local_tx_chan);
                g_sd_ctx.local_tx_chan = NULL;
                ESP_LOGE(TAG, "Failed to init I2S TX std mode: %s", esp_err_to_name(err));
                return err;
            }
        }
        tx_chan = g_sd_ctx.local_tx_chan;
    }

    // 依規範依序執行 disable -> reconfig_std_clock -> enable，確保動態切換不變調
    esp_err_t dis_err = i2s_channel_disable(tx_chan);
    if (dis_err != ESP_OK && dis_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "i2s_channel_disable returned %s", esp_err_to_name(dis_err));
    }

    i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    esp_err_t err = i2s_channel_reconfig_std_clock(tx_chan, &clk_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to reconfig I2S clock to %" PRIu32 " Hz: %s",
                 sample_rate, esp_err_to_name(err));
        return err;
    }

    err = i2s_channel_enable(tx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to enable I2S TX channel: %s", esp_err_to_name(err));
        return err;
    }

    *out_chan = tx_chan;
    return ESP_OK;
}

// -----------------------------------------------------------------------------
// 內部輔助：WAV 標頭解析與分段讓鎖播放（<= 4096B）
// -----------------------------------------------------------------------------


typedef struct {
    uint16_t audio_format;
    uint16_t num_channels;
    uint32_t sample_rate;
    uint16_t bits_per_sample;
    uint32_t data_bytes;
} wav_info_t;

static esp_err_t parse_wav_header_locked(FILE *fp, wav_info_t *out_info)
{
    uint8_t riff_hdr[12];
    if (fread(riff_hdr, 1, sizeof(riff_hdr), fp) != sizeof(riff_hdr)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (memcmp(riff_hdr, "RIFF", 4) != 0 || memcmp(&riff_hdr[8], "WAVE", 4) != 0) {
        return ESP_ERR_INVALID_ARG;
    }

    bool fmt_found  = false;
    bool data_found = false;
    memset(out_info, 0, sizeof(wav_info_t));

    while (!feof(fp)) {
        uint8_t chunk_hdr[8];
        if (fread(chunk_hdr, 1, sizeof(chunk_hdr), fp) != sizeof(chunk_hdr)) {
            break;
        }
        uint32_t chunk_size = (uint32_t)chunk_hdr[4] |
                              ((uint32_t)chunk_hdr[5] << 8) |
                              ((uint32_t)chunk_hdr[6] << 16) |
                              ((uint32_t)chunk_hdr[7] << 24);

        if (memcmp(chunk_hdr, "fmt ", 4) == 0) {
            if (chunk_size < 16U) {
                return ESP_ERR_INVALID_ARG;
            }
            uint8_t fmt_buf[16];
            if (fread(fmt_buf, 1, sizeof(fmt_buf), fp) != sizeof(fmt_buf)) {
                return ESP_ERR_INVALID_SIZE;
            }
            out_info->audio_format    = (uint16_t)fmt_buf[0] | ((uint16_t)fmt_buf[1] << 8);
            out_info->num_channels    = (uint16_t)fmt_buf[2] | ((uint16_t)fmt_buf[3] << 8);
            out_info->sample_rate     = (uint32_t)fmt_buf[4] |
                                        ((uint32_t)fmt_buf[5] << 8) |
                                        ((uint32_t)fmt_buf[6] << 16) |
                                        ((uint32_t)fmt_buf[7] << 24);
            out_info->bits_per_sample = (uint16_t)fmt_buf[14] | ((uint16_t)fmt_buf[15] << 8);

            uint32_t remain = chunk_size - 16U;
            if ((chunk_size & 1U) != 0U) {
                remain++;
            }
            if (remain > 0U && fseek(fp, (long)remain, SEEK_CUR) != 0) {
                return ESP_FAIL;
            }
            fmt_found = true;
        } else if (memcmp(chunk_hdr, "data", 4) == 0) {
            out_info->data_bytes = chunk_size;
            data_found = true;
            break;
        } else {
            uint32_t skip = chunk_size + (chunk_size & 1U);
            if (fseek(fp, (long)skip, SEEK_CUR) != 0) {
                break;
            }
        }
    }

    if (!fmt_found || !data_found) {
        return ESP_ERR_NOT_FOUND;
    }
    if (out_info->audio_format != 1U || out_info->bits_per_sample != 16U ||
        (out_info->num_channels != 1U && out_info->num_channels != 2U) ||
        out_info->sample_rate == 0U) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    return ESP_OK;
}

esp_err_t sd_media_play_wav_file(const char *filepath)
{
    if (!sd_media_lock()) {
        return ESP_ERR_TIMEOUT;
    }

    FILE *fp = fopen(filepath, "rb");
    if (fp == NULL) {
        sd_media_unlock();
        return ESP_ERR_NOT_FOUND;
    }

    wav_info_t info;
    esp_err_t err = parse_wav_header_locked(fp, &info);
    sd_media_unlock();

    if (err != ESP_OK) {
        if (sd_media_lock()) {
            fclose(fp);
            sd_media_unlock();
        }
        return err;
    }

    i2s_chan_handle_t tx_chan = NULL;
    err = sd_media_acquire_i2s_tx(info.sample_rate, &tx_chan);
    if (err != ESP_OK) {
        if (sd_media_lock()) {
            fclose(fp);
            sd_media_unlock();
        }
        return err;
    }

    uint8_t *io_buf = (uint8_t *)heap_caps_malloc(SD_AUDIO_CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (io_buf == NULL) {
        io_buf = (uint8_t *)malloc(SD_AUDIO_CHUNK_BYTES);
    }
    if (io_buf == NULL) {
        (void)i2s_channel_disable(tx_chan);
        if (sd_media_lock()) {
            fclose(fp);
            sd_media_unlock();
        }
        return ESP_ERR_NO_MEM;
    }

    uint32_t remaining = info.data_bytes;
    size_t max_read = (info.num_channels == 1U) ? (SD_AUDIO_CHUNK_BYTES / 2U) : SD_AUDIO_CHUNK_BYTES;

    while (remaining > 0U && !g_sd_ctx.stop_requested) {
        size_t to_read = (remaining < max_read) ? (size_t)remaining : max_read;

        if (!sd_media_lock()) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        size_t nread = fread(io_buf, 1, to_read, fp);
        sd_media_unlock();

        if (nread == 0U) {
            break;
        }
        remaining -= (uint32_t)nread;

        size_t tx_bytes = nread;
        if (info.num_channels == 1U) {
            // 原地由後往前將單聲道 16-bit PCM 擴展為立體聲（L/R 相同）
            size_t mono_samples = nread / sizeof(int16_t);
            int16_t *pcm = (int16_t *)io_buf;
            for (size_t i = mono_samples; i > 0U; i--) {
                int16_t s = pcm[i - 1U];
                pcm[(i - 1U) * 2U]      = s;
                pcm[(i - 1U) * 2U + 1U] = s;
            }
            tx_bytes = mono_samples * 2U * sizeof(int16_t);
        }
        if (audio_engine_apply_volume_pcm != NULL) {
          audio_engine_apply_volume_pcm((int16_t *)io_buf, tx_bytes / sizeof(int16_t));
        }
        size_t bytes_written = 0U;
        err = i2s_channel_write(tx_chan, io_buf, tx_bytes, &bytes_written, pdMS_TO_TICKS(500));
        if (err != ESP_OK) {
            break;
        }
    }

    (void)i2s_channel_disable(tx_chan);
    free(io_buf);

    if (sd_media_lock()) {
        fclose(fp);
        sd_media_unlock();
    }

    return err;
}

