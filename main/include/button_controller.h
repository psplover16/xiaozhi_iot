#pragma once
#include <stdbool.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
/* T-06-02: GPIO 1 four-gesture controller.
 * Boot: button_controller_boot_unity_requested() samples the button
 * (10 ms, 50 ms bounce tolerance) and reports the >300 ms boot hold
 * that enters the Unity menu; a normal boot settles within 300 ms.
 * Runtime: button_controller_start() runs a dedicated 20 ms polling
 * task (core 0, above the net task) feeding the G-09 gesture machine
 * in net_manager (button_core.h + net_button.c dispatch: short =
 * barge-in/Wi-Fi, 1.5-3 s invalid, 3-10 s release = Web toggle,
 * 10 s held = factory reset with release suppressed). A dedicated
 * task keeps gestures responsive while the net task is blocked in a
 * cloud drain or HTTP upload. */
bool      button_controller_boot_unity_requested(void);
esp_err_t button_controller_start(void);
#ifdef __cplusplus
}
#endif
