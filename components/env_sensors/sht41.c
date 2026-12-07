/**
 * @file sht41.c
 * @brief Sensirion SHT41 Digital Temperature & Humidity Driver (I2C0, 0x44).
 */

#include "sht41.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "board_config.h"
#include "board_bsp.h"

static const char *TAG = "sht41";

#define SHT41_CMD_MEASURE_HIGH_PREC  0xFDU
#define SHT41_CMD_SOFT_RESET         0x94U
#define SHT41_MEAS_DELAY_TICKS       (pdMS_TO_TICKS(10) + 1U)
#define SHT41_RESET_DELAY_TICKS      (pdMS_TO_TICKS(2) + 1U)
#define SHT41_CRC8_POLYNOMIAL        0x31U
#define SHT41_CRC8_INIT              0xFFU

uint8_t sensirion_calc_crc8(const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0U) {
        return 0U;
    }

    uint8_t crc = SHT41_CRC8_INIT;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8U; bit++) {
            if ((crc & 0x80U) != 0U) {
                crc = (uint8_t)((crc << 1) ^ SHT41_CRC8_POLYNOMIAL);
            } else {
                crc = (uint8_t)(crc << 1);
            }
        }
    }
    return crc;
}

esp_err_t sht41_init(void)
{
    if (!board_i2c_is_device_online(I2C_ADDR_SHT41)) {
        ESP_LOGW(TAG, "SHT41 (0x%02X) offline on I2C0", I2C_ADDR_SHT41);
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t cmd = SHT41_CMD_SOFT_RESET;
    esp_err_t err = board_i2c_write(I2C_ADDR_SHT41, &cmd, 1U);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SHT41 soft reset failed: %s", esp_err_to_name(err));
        return err;
    }

    vTaskDelay(SHT41_RESET_DELAY_TICKS);
    ESP_LOGI(TAG, "SHT41 initialized (0x%02X)", I2C_ADDR_SHT41);
    return ESP_OK;
}

esp_err_t sht41_read(float *out_temp, float *out_humi)
{
    if (out_temp == NULL || out_humi == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_temp = SHT41_INVALID_TEMP;
    *out_humi = SHT41_INVALID_HUMI;

    uint8_t cmd = SHT41_CMD_MEASURE_HIGH_PREC;
    esp_err_t err = board_i2c_write(I2C_ADDR_SHT41, &cmd, 1U);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SHT41 trigger failed: %s", esp_err_to_name(err));
        return ESP_ERR_INVALID_CRC;
    }

    vTaskDelay(SHT41_MEAS_DELAY_TICKS);

    uint8_t rx_buf[6] = {0};
    err = board_i2c_read(I2C_ADDR_SHT41, rx_buf, sizeof(rx_buf));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SHT41 read failed: %s", esp_err_to_name(err));
        return ESP_ERR_INVALID_CRC;
    }

    if (sensirion_calc_crc8(&rx_buf[0], 2U) != rx_buf[2] ||
        sensirion_calc_crc8(&rx_buf[3], 2U) != rx_buf[5]) {
        ESP_LOGW(TAG, "SHT41 CRC8 mismatch");
        return ESP_ERR_INVALID_CRC;
    }

    uint16_t raw_t  = (uint16_t)(((uint16_t)rx_buf[0] << 8) | (uint16_t)rx_buf[1]);
    uint16_t raw_rh = (uint16_t)(((uint16_t)rx_buf[3] << 8) | (uint16_t)rx_buf[4]);

    float temp = -45.0f + (175.0f * ((float)raw_t / 65535.0f));
    float humi = -6.0f + (125.0f * ((float)raw_rh / 65535.0f));

    if (humi < 0.0f) {
        humi = 0.0f;
    } else if (humi > 100.0f) {
        humi = 100.0f;
    }

    *out_temp = temp;
    *out_humi = humi;
    return ESP_OK;
}
