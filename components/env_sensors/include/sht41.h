#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SHT41_INVALID_TEMP  (-999.0f)
#define SHT41_INVALID_HUMI  (-1.0f)

/**
 * @brief Compute Sensirion CRC8 (poly 0x31, init 0xFF, xorout 0x00).
 */
uint8_t sensirion_calc_crc8(const uint8_t *data, size_t len);

/**
 * @brief Probe and soft-reset SHT41 sensor on I2C0 (0x44).
 */
esp_err_t sht41_init(void);

/**
 * @brief Trigger high-precision measurement (0xFD) and read temperature (C) & humidity (%RH).
 */
esp_err_t sht41_read(float *out_temp, float *out_humi);

#ifdef __cplusplus
}
#endif
