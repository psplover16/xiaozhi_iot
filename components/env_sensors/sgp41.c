/**
 * @file sgp41.c
 * @brief Sensirion SGP41 VOC & NOx Raw Signal I2C Driver (I2C0, 0x59).
 */

#include "sgp41.h"

#include <math.h>
#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "board_config.h"
#include "board_bsp.h"
#include "sht41.h"

static const char *TAG = "sgp41";

#define SGP41_CMD_EXEC_CONDITIONING  0x2612U
#define SGP41_CMD_MEASURE_RAW        0x2619U
#define SGP41_MEAS_DELAY_TICKS       (pdMS_TO_TICKS(50) + 1U)

static void sgp41_sanitize_compensation(float temp_c, float humi_rh, float *out_t, float *out_rh)
{
    bool temp_ok = !isnan(temp_c) && (temp_c >= -45.0f) && (temp_c <= 130.0f);
    bool humi_ok = !isnan(humi_rh) && (humi_rh >= 0.0f) && (humi_rh <= 100.0f);

    *out_t  = temp_ok ? temp_c : SGP41_DEFAULT_COMP_TEMP_C;
    *out_rh = humi_ok ? humi_rh : SGP41_DEFAULT_COMP_HUMI_RH;
}

void sgp41_compensation_ticks(float temp_c, float humi_rh,
                              uint16_t *out_ticks_humi, uint16_t *out_ticks_temp)
{
    float safe_t = SGP41_DEFAULT_COMP_TEMP_C;
    float safe_rh = SGP41_DEFAULT_COMP_HUMI_RH;
    sgp41_sanitize_compensation(temp_c, humi_rh, &safe_t, &safe_rh);
    if (out_ticks_humi != NULL)
        *out_ticks_humi = (uint16_t)((safe_rh * 65535.0f / 100.0f) + 0.5f);
    if (out_ticks_temp != NULL)
        *out_ticks_temp = (uint16_t)(((safe_t + 45.0f) * 65535.0f / 175.0f) + 0.5f);
}

static void sgp41_build_comp_packet(uint16_t cmd, float temp_c, float humi_rh, uint8_t tx_buf[8])
{
    uint16_t ticks_humi = 0, ticks_temp = 0;
    sgp41_compensation_ticks(temp_c, humi_rh, &ticks_humi, &ticks_temp);

    tx_buf[0] = (uint8_t)((cmd >> 8) & 0xFFU);
    tx_buf[1] = (uint8_t)(cmd & 0xFFU);
    tx_buf[2] = (uint8_t)((ticks_humi >> 8) & 0xFFU);
    tx_buf[3] = (uint8_t)(ticks_humi & 0xFFU);
    tx_buf[4] = sensirion_calc_crc8(&tx_buf[2], 2U);
    tx_buf[5] = (uint8_t)((ticks_temp >> 8) & 0xFFU);
    tx_buf[6] = (uint8_t)(ticks_temp & 0xFFU);
    tx_buf[7] = sensirion_calc_crc8(&tx_buf[5], 2U);
}

static esp_err_t sgp41_transact_comp(uint16_t cmd, float temp_c, float humi_rh,
                                     uint8_t *rx_buf, size_t rx_len)
{
    uint8_t tx_buf[8] = {0};
    sgp41_build_comp_packet(cmd, temp_c, humi_rh, tx_buf);

    esp_err_t err = board_i2c_write(I2C_ADDR_SGP41, tx_buf, sizeof(tx_buf));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SGP41 cmd 0x%04X write failed: %s", cmd, esp_err_to_name(err));
        return err;
    }

    vTaskDelay(SGP41_MEAS_DELAY_TICKS);

    err = board_i2c_read(I2C_ADDR_SGP41, rx_buf, rx_len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SGP41 cmd 0x%04X read failed: %s", cmd, esp_err_to_name(err));
        return err;
    }

    return ESP_OK;
}

esp_err_t sgp41_init(void)
{
    if (!board_i2c_is_device_online(I2C_ADDR_SGP41)) {
        ESP_LOGW(TAG, "SGP41 (0x%02X) offline on I2C0", I2C_ADDR_SGP41);
        return ESP_ERR_NOT_FOUND;
    }

    ESP_LOGI(TAG, "SGP41 initialized (0x%02X)", I2C_ADDR_SGP41);
    return ESP_OK;
}

esp_err_t sgp41_execute_conditioning(float temp_c, float humi_rh, uint16_t *out_sraw_voc)
{
    if (out_sraw_voc == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_sraw_voc = SGP41_INVALID_RAW;

    uint8_t rx_buf[3] = {0};
    esp_err_t err = sgp41_transact_comp(SGP41_CMD_EXEC_CONDITIONING, temp_c, humi_rh,
                                        rx_buf, sizeof(rx_buf));
    if (err != ESP_OK) {
        return err;
    }

    if (sensirion_calc_crc8(&rx_buf[0], 2U) != rx_buf[2]) {
        ESP_LOGW(TAG, "SGP41 conditioning CRC8 mismatch");
        return ESP_ERR_INVALID_CRC;
    }

    *out_sraw_voc = (uint16_t)(((uint16_t)rx_buf[0] << 8) | (uint16_t)rx_buf[1]);
    return ESP_OK;
}

esp_err_t sgp41_measure_raw(float temp_c, float humi_rh, uint16_t *out_sraw_voc, uint16_t *out_sraw_nox)
{
    if (out_sraw_voc == NULL || out_sraw_nox == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_sraw_voc = SGP41_INVALID_RAW;
    *out_sraw_nox = SGP41_INVALID_RAW;

    uint8_t rx_buf[6] = {0};
    esp_err_t err = sgp41_transact_comp(SGP41_CMD_MEASURE_RAW, temp_c, humi_rh,
                                        rx_buf, sizeof(rx_buf));
    if (err != ESP_OK) {
        return err;
    }

    if (sensirion_calc_crc8(&rx_buf[0], 2U) != rx_buf[2] ||
        sensirion_calc_crc8(&rx_buf[3], 2U) != rx_buf[5]) {
        ESP_LOGW(TAG, "SGP41 measure_raw CRC8 mismatch");
        return ESP_ERR_INVALID_CRC;
    }

    *out_sraw_voc = (uint16_t)(((uint16_t)rx_buf[0] << 8) | (uint16_t)rx_buf[1]);
    *out_sraw_nox = (uint16_t)(((uint16_t)rx_buf[3] << 8) | (uint16_t)rx_buf[4]);
    return ESP_OK;
}
