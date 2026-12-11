#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "system_types.h"
#include "ssd1306_fonts.h"
/* Internal shared UI state (G-11 split of the old 387-line oled_ui.c). */
typedef struct {
    bool            has_record;
    bool            has_stats;
    bool            has_live;
    sensor_record_t record;
    env_stats_t     stats;
    sensor_live_cache_t live;
    uint8_t         alert_flags;
    net_mode_t      net_mode;
    char            net_label[24];
    uint16_t        sync_pending;   /* unsynced count (G-03/G-05判定) */
    bool            sd_present;
    bool            sgp41_warning;  /* G-08, independent of sound switch */
    xiaozhi_icon_t  voice_icon;
    bool            recording;
    uint32_t        rec_elapsed_s;
    uint32_t        frame;          /* 10 FPS frame counter */
} oled_ui_state_t;

void oled_render_top(const oled_ui_state_t *s);
void oled_render_middle(const oled_ui_state_t *s);
void oled_render_bottom(const oled_ui_state_t *s);
