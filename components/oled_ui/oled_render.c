#include "oled_render.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>
#include "oled_ssd1306.h"

/* T-04-04 top status bar (y 0..12): ONLINE/OFFLINE + [WEB] left;
 * Sync:<n>, blinking !90% at EEPROM warn threshold, SGP41 warning
 * marker (shown regardless of warn-sound switch), Wi-Fi/SD icons. */
static void draw_wifi_icon(uint8_t x, uint8_t y, bool online)
{
    if (!online) {
        oled_fb_draw_str(x, y, "x", false);
        return;
    }
    for (int i = 0; i < 3; i++) {
        uint8_t h = (uint8_t)(2 + i * 3);
        oled_fb_fill_rect((uint8_t)(x + i * 3), (uint8_t)(y + 8 - h), 2, h, true);
    }
}

static void draw_sd_icon(uint8_t x, uint8_t y, bool present)
{
    oled_fb_fill_rect(x, y, 8, 1, true);
    oled_fb_fill_rect(x, (uint8_t)(y + 7), 8, 1, true);
    oled_fb_fill_rect(x, y, 1, 8, true);
    oled_fb_fill_rect((uint8_t)(x + 7), y, 1, 8, true);
    if (present) oled_fb_fill_rect((uint8_t)(x + 3), (uint8_t)(y + 2), 2, 4, true);
}

void oled_render_top(const oled_ui_state_t *s)
{
    bool blink = ((s->frame / 5U) & 1U) == 0U; /* 500 ms phase */
    char left[24];
    const char *net = (s->net_mode == NET_MODE_ONLINE) ? "ONLINE" : "OFFLINE";
    if (s->net_mode == NET_MODE_WEB_CFG)
        snprintf(left, sizeof(left), "OFFLINE[WEB]");
    else
        snprintf(left, sizeof(left), "%s", net);
    oled_fb_draw_str(0, 2, left, false);

    char right[24] = "";
    const char *storage = NULL;
    if (s->alert_flags & STORAGE_ALERT_SD_FULL) storage = "!SD FULL";
    else if (s->alert_flags & STORAGE_ALERT_SD_LOW) storage = "!SD LOW";
    else if (s->alert_flags & STORAGE_ALERT_EEPROM_WARN) storage = "!90%";
    /* !AIR must never be permanently masked by a storage warning:
     * when both are active they alternate on the 500 ms blink. */
    if (s->sgp41_warning && storage != NULL)
        snprintf(right, sizeof(right), "%s", blink ? storage : "!AIR");
    else if (s->sgp41_warning)
        snprintf(right, sizeof(right), "!AIR");
    else if (storage != NULL)
        snprintf(right, sizeof(right), "%s", storage);
    else
        snprintf(right, sizeof(right), "Sync:%u", (unsigned)s->sync_pending);
    uint8_t rx = (uint8_t)(128 - 20 - strlen(right) * 6);
    oled_fb_draw_str(rx, 2, right, false);
    draw_wifi_icon(110, 2, s->net_mode == NET_MODE_ONLINE);
    draw_sd_icon(120, 2, s->sd_present);
    oled_fb_draw_hline(0, 12, OLED_WIDTH, true);
}

/* T-04-05 center (y 14..44): big HH:MM:SS clock (13 px advance,
 * glyph blank columns overlap), five-state icon at right with
 * 500 ms frame toggle; REC replaces clock with blinking dot +
 * elapsed MM:SS. */
static void draw_big_time(uint8_t x, uint8_t y, const char *hhmmss)
{
    for (int i = 0; hhmmss[i] && i < 8; i++)
        ssd1306_draw_char_16x24((uint8_t)(x + i * 13), y, hhmmss[i]);
}

void oled_render_middle(const oled_ui_state_t *s)
{
    uint8_t frame = (uint8_t)((s->frame / 5U) & 1U);
    char buf[16];
    if (s->recording) {
        if (frame == 0) oled_fb_fill_rect(2, 20, 8, 8, true); /* blink dot */
        oled_fb_draw_str(14, 20, "REC", false);
        snprintf(buf, sizeof(buf), "%02lu:%02lu",
                 (unsigned long)(s->rec_elapsed_s / 60U),
                 (unsigned long)(s->rec_elapsed_s % 60U));
        draw_big_time(38, 16, buf);
    } else if (time(NULL) >= (time_t)1704067200) {
        /* Live system clock (DS3231/NTP), not the last archive
         * record's timestamp (stale up to log_interval, wrong
         * after NTP sync). 1704067200 = 2024-01-01 plausibility. */
        time_t ts = time(NULL);
        struct tm tm_now = {0};
        localtime_r(&ts, &tm_now);
        snprintf(buf, sizeof(buf), "%02d:%02d:%02d",
                 tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
        draw_big_time(0, 16, buf);
    } else {
        oled_fb_draw_str(24, 24, "--:--:--", false);
    }
    ssd1306_draw_xiaozhi_icon(110, 14, s->voice_icon, frame);
    oled_fb_draw_hline(0, 44, OLED_WIDTH, true);
}

/* T-04-06 bottom (y 46..63): two pages alternating every 4 s.
 * Page0 environment, Page1 air quality. Warmup/invalid/warning are
 * shown explicitly, never as fake-normal values. Rating aligns
 * with VOC index (GOOD <150, MID <250, BAD >=250 = warn default). */
static const char *air_rating(uint16_t voc)
{
    return voc < 150 ? "GOOD" : voc < 250 ? "MID" : "BAD";
}

void oled_render_bottom(const oled_ui_state_t *s)
{
    char line[28];
    uint8_t page = (uint8_t)((s->frame / 40U) & 1U); /* 4 s at 10 FPS */
    if (page == 0) {
        if (s->has_live && (s->live.sensor_status_mask & SENSOR_STATUS_SHT41_VALID)) {
            if (s->live.sensor_status_mask & SENSOR_STATUS_GY30_VALID)
                snprintf(line, sizeof(line), "%.1fC | %.0f%% | %luLx",
                         (double)s->live.current_temp,
                         (double)s->live.current_humi,
                         (unsigned long)s->live.current_lux);
            else /* lux invalid: never show stale value as current */
                snprintf(line, sizeof(line), "%.1fC | %.0f%% | ----Lx",
                         (double)s->live.current_temp,
                         (double)s->live.current_humi);
        } else if (s->has_record && (s->record.status_flags & REC_FLAG_SHT41_VALID)) {
            if (s->record.status_flags & REC_FLAG_GY30_VALID)
                snprintf(line, sizeof(line), "%d.%dC | %u%% | %luLx",
                         s->record.temperature / 10,
                         abs(s->record.temperature) % 10,
                         (unsigned)(s->record.humidity / 10),
                         (unsigned long)s->record.lux);
            else
                snprintf(line, sizeof(line), "%d.%dC | %u%% | ----Lx",
                         s->record.temperature / 10,
                         abs(s->record.temperature) % 10,
                         (unsigned)(s->record.humidity / 10));
        }
        else
            snprintf(line, sizeof(line), "--.-C | --%% | ----Lx");
        oled_fb_draw_str(0, 50, line, false);
    } else {
        if (!s->has_live)
            snprintf(line, sizeof(line), "VOC:--- | NOx:---");
        else if (s->live.sensor_status_mask & SENSOR_STATUS_SGP41_WARMUP)
            snprintf(line, sizeof(line), "VOC:WARMUP..."); /* 45 s warmup */
        else if (!(s->live.sensor_status_mask & SENSOR_STATUS_SGP41_VALID) ||
                 s->live.current_voc == INVALID_VOC_VALUE)
            snprintf(line, sizeof(line), "VOC:INVALID !");
        else if (s->sgp41_warning)
            snprintf(line, sizeof(line), "VOC:%u NOx:%u !WARN",
                     s->live.current_voc, s->live.current_nox);
        else
            snprintf(line, sizeof(line), "VOC:%u | NOx:%u [%s]",
                     s->live.current_voc, s->live.current_nox,
                     air_rating(s->live.current_voc));
        oled_fb_draw_str(0, 50, line, false);
    }
    /* page dots */
    oled_fb_fill_rect(120, 58, 3, 3, page == 0);
    oled_fb_fill_rect(125, 58, 3, 3, page == 1);
}
