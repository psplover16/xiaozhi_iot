#pragma once

#include "../../board_config/include/board_config.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t board_bsp_init(void);
bool      board_btn_is_pressed(void);

/* T-06-03: non-blocking SNTP (configured server + pool.ntp.org
 * fallback, TZ from offset, default UTC+8). On sync the callback
 * writes local time back to the DS3231 (registered by main, since
 * the RTC driver lives in env_sensors). */
typedef esp_err_t (*time_sync_rtc_write_cb)(void *ctx);
esp_err_t time_sync_start(const char *ntp_server, int8_t tz_offset_hours,
                          time_sync_rtc_write_cb rtc_cb, void *rtc_ctx);
bool      time_sync_is_synced(void);

#ifdef __cplusplus
}
#endif
