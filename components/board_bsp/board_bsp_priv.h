#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize I2C0 master bus and pre-register core device handles.
 */
esp_err_t board_bsp_i2c_init(void);
void      time_sync_init(void); /* T-06-03 mutex, from board_init */

#ifdef __cplusplus
}
#endif
