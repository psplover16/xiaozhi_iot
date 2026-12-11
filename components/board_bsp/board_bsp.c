/**
 * @file board_bsp.c
 * @brief Board Support Package / Hardware Configuration for Xiaozhi IoT
 *
 * Implements hardware mutexes, I2C/SPI2/button initialization, and CRC utilities.
 * Compliant with ESP-IDF v6.1.1 and C11 standard (LEDC backlight removed).
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_log.h"
#include "esp_err.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "board_config.h"
#include "board_bsp_priv.h"

static const char *TAG = "board_bsp";

static SemaphoreHandle_t s_i2c_bus_mutex = NULL;
static SemaphoreHandle_t s_spi_sd_mutex  = NULL;
static i2s_chan_handle_t s_i2s_rx_handle = NULL;
static i2s_chan_handle_t s_i2s_tx_handle = NULL;
static bool s_board_initialized = false;

SemaphoreHandle_t board_get_i2c_mutex(void)
{
    if (s_i2c_bus_mutex == NULL) {
        s_i2c_bus_mutex = xSemaphoreCreateMutex();
    }
    return s_i2c_bus_mutex;
}

SemaphoreHandle_t board_get_sd_mutex(void)
{
    if (s_spi_sd_mutex == NULL) {
        s_spi_sd_mutex = xSemaphoreCreateMutex();
    }
    return s_spi_sd_mutex;
}

esp_err_t board_init(void)
{
    if (s_board_initialized) {
        return ESP_OK;
    }

    time_sync_init();
    if (board_get_i2c_mutex() == NULL || board_get_sd_mutex() == NULL) {
        ESP_LOGE(TAG, "Failed to create hardware mutexes");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = board_bsp_i2c_init();
    if (err != ESP_OK) {
        return err;
    }

    // 使用 spi_bus_initialize() 初始化 SPI2_HOST（DMA 自動通道），供後續 SD 卡掛載使用
    spi_bus_config_t spi_bus_cfg = {
        .mosi_io_num = (gpio_num_t)BOARD_PIN_SD_MOSI,
        .miso_io_num = (gpio_num_t)BOARD_PIN_SD_MISO,
        .sclk_io_num = (gpio_num_t)BOARD_PIN_SD_CLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };
    err = spi_bus_initialize(SPI2_HOST, &spi_bus_cfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "Failed to initialize SPI2 bus: %s", esp_err_to_name(err));
        return err;
    }

    // 初始化 GPIO 1 為輸入模式並開啟內部上拉（GPIO_PULLUP_ONLY）
    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << BOARD_PIN_MODE_BTN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&btn_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure Mode Button GPIO: %s", esp_err_to_name(err));
        return err;
    }

    s_board_initialized = true;
    ESP_LOGI(TAG, "Board BSP initialized: I2C0, SPI2, Button(GPIO 1) ready");
    return ESP_OK;
}

esp_err_t board_bsp_init(void)
{
    return board_init();
}

bool board_btn_is_pressed(void)
{
    return (gpio_get_level((gpio_num_t)BOARD_PIN_MODE_BTN) == 0);
}

i2s_chan_handle_t board_get_i2s_rx_chan(void)
{
    return s_i2s_rx_handle;
}

i2s_chan_handle_t board_get_i2s_tx_chan(void)
{
    return s_i2s_tx_handle;
}

void board_set_i2s_rx_chan(i2s_chan_handle_t chan) { s_i2s_rx_handle = chan; }
void board_set_i2s_tx_chan(i2s_chan_handle_t chan) { s_i2s_tx_handle = chan; }

/* =========================================================================
 * 標準校驗演算法（CRC16-MODBUS & IEEE 802.3 CRC32）
 * ========================================================================= */

uint16_t board_calc_crc16(const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) {
        return 0;
    }
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i];
        for (int j = 0; j < 8; j++) {
            if (crc & 0x0001) {
                crc = (crc >> 1) ^ 0xA001;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

uint32_t board_calc_crc32(const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) {
        return 0;
    }
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int j = 0; j < 8; j++) {
            if (crc & 1) {
                crc = (crc >> 1) ^ 0xEDB88320UL;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc ^ 0xFFFFFFFFUL;
}
