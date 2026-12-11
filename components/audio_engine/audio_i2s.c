/* I2S 雙通道標準配置（T-03-01，自 audio_engine.c 依 G-11 拆出）。
 * RX：I2S_NUM_0，INMP441，BCLK=4/WS=5/DIN=6，16 kHz，32-bit stereo slot，
 *     有效資料高 16 位（見 audio_pcm_format.h 抽取方式）。
 * TX：I2S_NUM_1，MAX98357A，BCLK=15/LRC=16/DOUT=7，Philips 16-bit stereo，
 *     auto_clear 使 disable 時 DMA 送零。兩通道獨立時鐘、互不阻塞。
 * 建立後註冊至 board_bsp 共用 handle，sd_media 播放沿用同一 TX 通道，
 * 不再各自懶建立造成 I2S_NUM_1 衝突。TX 建立失敗不阻擋 RX（降級：
 * sd_media 仍可懶建立），但記錄錯誤且 getter 回 NULL。 */
#include "audio_engine.h"
#include "audio_engine_priv.h"
#include "board_bsp.h"

#include "driver/i2s_std.h"
#include "esp_log.h"

static const char *TAG = "audio_i2s";

#define AUDIO_I2S_RX_RATE_HZ    16000U
#define AUDIO_I2S_TX_RATE_HZ    16000U
#define AUDIO_I2S_RX_DMA_DESC   6
#define AUDIO_I2S_RX_DMA_FRAME  512U
#define AUDIO_I2S_TX_DMA_DESC   8
#define AUDIO_I2S_TX_DMA_FRAME  160U /* 8*160=1280 frames = 80 ms @16 kHz */

static i2s_chan_handle_t s_rx_chan = NULL;
static i2s_chan_handle_t s_tx_chan = NULL;

i2s_chan_handle_t audio_engine_get_rx_chan(void) { return s_rx_chan; }
i2s_chan_handle_t audio_engine_get_tx_chan(void) { return s_tx_chan; }

static esp_err_t init_rx_chan(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = AUDIO_I2S_RX_DMA_DESC;
    chan_cfg.dma_frame_num = AUDIO_I2S_RX_DMA_FRAME;
    esp_err_t err = i2s_new_channel(&chan_cfg, NULL, &s_rx_chan);
    if (err != ESP_OK) return err;

    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_I2S_RX_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)BOARD_PIN_I2S_MIC_BCLK,
            .ws   = (gpio_num_t)BOARD_PIN_I2S_MIC_WS,
            .dout = I2S_GPIO_UNUSED,
            .din  = (gpio_num_t)BOARD_PIN_I2S_MIC_DIN,
            .invert_flags = {false, false, false},
        },
    };
    err = i2s_channel_init_std_mode(s_rx_chan, &std_cfg);
    if (err == ESP_OK) err = i2s_channel_enable(s_rx_chan);
    if (err != ESP_OK) {
        i2s_del_channel(s_rx_chan);
        s_rx_chan = NULL;
        return err;
    }
    board_set_i2s_rx_chan(s_rx_chan);
    return ESP_OK;
}

static esp_err_t init_tx_chan(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = AUDIO_I2S_TX_DMA_DESC;
    chan_cfg.dma_frame_num = AUDIO_I2S_TX_DMA_FRAME;
    chan_cfg.auto_clear = true;
    esp_err_t err = i2s_new_channel(&chan_cfg, &s_tx_chan, NULL);
    if (err != ESP_OK) return err;

    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_I2S_TX_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)BOARD_PIN_I2S_SPK_BCLK,
            .ws   = (gpio_num_t)BOARD_PIN_I2S_SPK_LRC,
            .dout = (gpio_num_t)BOARD_PIN_I2S_SPK_DOUT,
            .din  = I2S_GPIO_UNUSED,
            .invert_flags = {false, false, false},
        },
    };
    err = i2s_channel_init_std_mode(s_tx_chan, &std_cfg);
    if (err != ESP_OK) {
        i2s_del_channel(s_tx_chan);
        s_tx_chan = NULL;
        return err;
    }
    /* TX 維持 disabled，播放時由 sd_media_acquire_i2s_tx reconfig+enable。 */
    board_set_i2s_tx_chan(s_tx_chan);
    return ESP_OK;
}

esp_err_t audio_i2s_init(void)
{
    if (s_rx_chan != NULL) return ESP_OK;
    esp_err_t err = init_rx_chan();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S RX init failed: %s", esp_err_to_name(err));
        return err;
    }
    err = init_tx_chan();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S TX init failed (RX only, sd_media fallback): %s",
                 esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "I2S RX(I2S0 32b stereo)/TX(I2S1 Philips 16b) ready");
    }
    return ESP_OK;
}

esp_err_t audio_i2s_tx_disable_flush(void)
{
    /* TX 降級時 sd_media 懶建立的通道註冊於 board handle，一併涵蓋 */
    i2s_chan_handle_t chan = (s_tx_chan != NULL) ? s_tx_chan
                                                 : board_get_i2s_tx_chan();
    if (chan == NULL) return ESP_ERR_INVALID_STATE;
    esp_err_t err = i2s_channel_disable(chan);
    /* disable 停 DMA；auto_clear 使殘留緩衝送零而非重播舊資料。 */
    return (err == ESP_ERR_INVALID_STATE) ? ESP_OK : err;
}
