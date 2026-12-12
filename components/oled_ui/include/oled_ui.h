#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "system_types.h"
#include "ssd1306_fonts.h"
#ifdef __cplusplus
extern "C" {
#endif
esp_err_t oled_ui_init(void);
void      oled_ui_update_sensor(const sensor_record_t *rec, const env_stats_t *stats);
void      oled_ui_update_live(const sensor_live_cache_t *live);
void      oled_ui_set_alert_flags(uint8_t alert_flags);
void      oled_ui_set_net_status(net_mode_t mode, const char *ip_or_ssid);
void      oled_ui_adjust_contrast_by_lux(uint32_t lux); /* valid lux only */
void      oled_ui_set_auto_dimming(bool enabled); /* cfg auto_dimming_en */
void      oled_ui_set_sync_pending(uint16_t unsynced_count);
void      oled_ui_set_sd_present(bool present);
void      oled_ui_set_sgp41_warning(bool warning);
void      oled_ui_set_voice_icon(xiaozhi_icon_t icon);
void      oled_ui_set_recording(bool recording, uint32_t elapsed_s);
#ifdef __cplusplus
}
#endif
