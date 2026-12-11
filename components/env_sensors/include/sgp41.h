#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SGP41_DEFAULT_COMP_TEMP_C   25.0f
#define SGP41_DEFAULT_COMP_HUMI_RH  50.0f
#define SGP41_INVALID_RAW           0x0000U
#define SGP41_VOC_INDEX_BASELINE    100
#define SGP41_NOX_INDEX_BASELINE    1

/**
 * @brief Probe SGP41 sensor on I2C0 (0x59).
 */
esp_err_t sgp41_init(void);

/**
 * @brief Convert compensation temp/humidity to SGP41 ticks
 *        (datasheet scaling, rounded). Invalid/out-of-range inputs
 *        fall back to SGP41_DEFAULT_COMP_* per channel. Pure
 *        function; the same conversion builds the I2C packet.
 */
void sgp41_compensation_ticks(float temp_c, float humi_rh,
                              uint16_t *out_ticks_humi, uint16_t *out_ticks_temp);

/**
 * @brief Execute SGP41 conditioning (0x2612) for initial startup (<= 10s), returns VOC raw ticks.
 */
esp_err_t sgp41_execute_conditioning(float temp_c, float humi_rh, uint16_t *out_sraw_voc);

/**
 * @brief Measure compensated SRAW VOC and NOx signals (0x2619) from SGP41.
 *        Falls back to 25C / 50%RH when temp_c or humi_rh is invalid/out-of-range.
 */
esp_err_t sgp41_measure_raw(float temp_c, float humi_rh, uint16_t *out_sraw_voc, uint16_t *out_sraw_nox);

/**
 * @brief Initialize VOC and NOx Gas Index Algorithm state machines.
 */
void sgp41_algo_init(void);

/**
 * @brief Feed raw SGP41 ticks (1 Hz) into Gas Index state machine to compute VOC/NOx indices (1..500; algo clamps to [1,500]).
 */
esp_err_t sgp41_algo_process_raw(uint16_t sraw_voc, uint16_t sraw_nox, bool conditioning_only,
                                 int32_t *out_voc_idx, int32_t *out_nox_idx);

/**
 * @brief Read SGP41 with RH/T compensation (1 Hz cadence) and convert to VOC & NOx indices (1..500).
 */
esp_err_t sgp41_get_indices(float temp_c, float humi_rh, int32_t *out_voc_idx, int32_t *out_nox_idx);

#ifdef __cplusplus
}
#endif
