#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SGP41_DEFAULT_COMP_TEMP_C   25.0f
#define SGP41_DEFAULT_COMP_HUMI_RH  50.0f
#define SGP41_INVALID_RAW           0x0000U

/**
 * @brief Probe SGP41 sensor on I2C0 (0x59).
 */
esp_err_t sgp41_init(void);

/**
 * @brief Execute SGP41 conditioning (0x2612) for initial startup (<= 10s), returns VOC raw ticks.
 */
esp_err_t sgp41_execute_conditioning(float temp_c, float humi_rh, uint16_t *out_sraw_voc);

/**
 * @brief Measure compensated SRAW VOC and NOx signals (0x2619) from SGP41.
 *        Falls back to 25C / 50%RH when temp_c or humi_rh is invalid/out-of-range.
 */
esp_err_t sgp41_measure_raw(float temp_c, float humi_rh, uint16_t *out_sraw_voc, uint16_t *out_sraw_nox);

#ifdef __cplusplus
}
#endif
