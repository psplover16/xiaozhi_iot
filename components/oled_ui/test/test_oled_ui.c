/* T-04-07 Phase 4 OLED tests: fonts/icons, dimmer hysteresis,
 * top/center/bottom rendering combos, SGP41 warning (G-08).
 * Framebuffer assertions only; no panel required (headless OK). */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"
#include "system_types.h"
#include "oled_ui.h"
#include "oled_ssd1306.h"
#include "ssd1306_fonts.h"
#include "oled_dimmer.h"
#include "sgp41_warn.h"

static uint32_t fb_bits(int page_from, int page_to)
{
    const uint8_t *fb = oled_ssd1306_get_framebuffer();
    uint32_t n = 0;
    for (int i = page_from * 128; i < page_to * 128; i++)
        n += __builtin_popcount(fb[i]);
    return n;
}

TEST_CASE("T-04-01/02 fonts and icons are compact and draw", "[oled][phase4]")
{
    TEST_ASSERT_EQUAL_UINT32(528, sizeof(font_16x24_digits));
    TEST_ASSERT_EQUAL_UINT32(5 * 2 * 32, sizeof(xiaozhi_icons));
    oled_fb_clear();
    ssd1306_draw_char_16x24(0, 0, '8');
    ssd1306_draw_char_16x24(16, 0, ':');
    TEST_ASSERT_GREATER_THAN_UINT32(80, fb_bits(0, 3));
    oled_fb_clear();
    for (int i = 0; i < XIAOZHI_ICON_COUNT; i++)
        for (int f = 0; f < 2; f++) {
            oled_fb_clear();
            ssd1306_draw_xiaozhi_icon(0, 0, (xiaozhi_icon_t)i, (uint8_t)f);
            TEST_ASSERT_GREATER_THAN_UINT32(15, fb_bits(0, 2));
        }
    /* out-of-bounds draws clip, never corrupt */
    ssd1306_draw_char_16x24(120, 50, '9');
    ssd1306_draw_xiaozhi_icon(124, 60, XIAOZHI_ICON_IDLE, 0);
    ssd1306_draw_char_16x24(0, 0, 'A'); /* unsupported: no-op */
}

TEST_CASE("T-04-03 dimmer three levels with hysteresis", "[oled][phase4]")
{
    oled_dimmer_t d;
    oled_dimmer_init(&d);
    TEST_ASSERT_EQUAL_INT(0x7F, oled_dimmer_step(&d, 100, 0));
    TEST_ASSERT_EQUAL_INT(-1, oled_dimmer_step(&d, 10, 1000));
    TEST_ASSERT_EQUAL_INT(-1, oled_dimmer_step(&d, 100, 2000)); /* shadow */
    TEST_ASSERT_EQUAL_INT(-1, oled_dimmer_step(&d, 10, 3000));
    TEST_ASSERT_EQUAL_INT(0x10, oled_dimmer_step(&d, 10, 6000));
    TEST_ASSERT_EQUAL_INT(-1, oled_dimmer_step(&d, 21, 20000)); /* band */
    TEST_ASSERT_EQUAL_INT(-1, oled_dimmer_step(&d, 500, 21000));
    TEST_ASSERT_EQUAL_INT(0xFF, oled_dimmer_step(&d, 500, 24000));
    TEST_ASSERT_EQUAL_INT(-1, oled_dimmer_step(&d, 290, 40000)); /* band */
}

TEST_CASE("T-04-04/05/06 three-section rendering combos", "[oled][phase4]")
{
    esp_err_t ret = oled_ui_init();
    TEST_ASSERT_TRUE(ret == ESP_OK || ret == ESP_ERR_NOT_FOUND);
    sensor_record_t rec = {0};
    rec.timestamp = 1795017600U;
    rec.temperature = 265; rec.humidity = 550; rec.lux = 320;
    rec.voc_index = 120; rec.nox_index = 15;
    rec.status_flags = REC_FLAG_SHT41_VALID | REC_FLAG_SGP41_VALID |
                       REC_FLAG_GY30_VALID | REC_FLAG_RTC_SYNCED;
    env_stats_t stats = {0};
    stats.valid_count = 42;
    sensor_live_cache_t live = {0};
    live.current_temp = 26.5f; live.current_humi = 55.0f;
    live.current_lux = 320; live.current_voc = 120; live.current_nox = 15;
    live.sensor_status_mask = SENSOR_STATUS_SHT41_VALID |
                              SENSOR_STATUS_SGP41_VALID | SENSOR_STATUS_GY30_VALID;
    oled_ui_set_net_status(NET_MODE_ONLINE, "192.168.1.50");
    oled_ui_set_sync_pending(128);
    oled_ui_set_sd_present(true);
    oled_ui_update_sensor(&rec, &stats);
    oled_ui_update_live(&live);
    vTaskDelay(pdMS_TO_TICKS(600));
    TEST_ASSERT_GREATER_THAN_UINT32(0, fb_bits(0, 2));  /* top */
    TEST_ASSERT_GREATER_THAN_UINT32(0, fb_bits(2, 6));  /* center clock */
    TEST_ASSERT_GREATER_THAN_UINT32(0, fb_bits(6, 8));  /* bottom page0 */
    /* warning + EEPROM warn + REC combo */
    oled_ui_set_sgp41_warning(true);
    oled_ui_set_alert_flags(STORAGE_ALERT_EEPROM_WARN);
    oled_ui_set_recording(true, 165);
    vTaskDelay(pdMS_TO_TICKS(600));
    TEST_ASSERT_GREATER_THAN_UINT32(0, fb_bits(0, 8));
    oled_ui_set_recording(false, 0);
    oled_ui_set_sgp41_warning(false);
    oled_ui_set_alert_flags(STORAGE_ALERT_NONE);
    oled_ui_adjust_contrast_by_lux(1200);
    vTaskDelay(pdMS_TO_TICKS(200));
    oled_ui_adjust_contrast_by_lux(0);
    vTaskDelay(pdMS_TO_TICKS(200));
}

TEST_CASE("G-08 SGP41 warning hysteresis/cooldown/defer", "[oled][phase4]")
{
    sgp41_warn_t w;
    sgp41_warn_cfg_t cfg = {250, 100, true, 10};
    sgp41_warn_init(&w, &cfg);
    sgp41_warn_result_t r = sgp41_warn_step(&w, 999, 999, false, false, 0);
    TEST_ASSERT_FALSE(r.warning); /* warmup: no false alarm */
    r = sgp41_warn_step(&w, 250, 10, true, false, 1000);
    TEST_ASSERT_TRUE(r.warning && r.beep_due);
    /* uncommitted (beep failed): due repeats next sample */
    r = sgp41_warn_step(&w, 250, 10, true, false, 1500);
    TEST_ASSERT_TRUE(r.beep_due);
    sgp41_warn_beep_done(&w, 1500); /* played: cooldown starts */
    r = sgp41_warn_step(&w, 240, 10, true, false, 2000);
    TEST_ASSERT_TRUE(r.warning && !r.beep_due); /* band + cooldown */
    r = sgp41_warn_step(&w, 225, 90, true, false, 3000);
    TEST_ASSERT_FALSE(r.warning); /* 90% clear */
    sgp41_warn_t w2;
    sgp41_warn_init(&w2, &cfg);
    r = sgp41_warn_step(&w2, 400, 0, true, true, 0);
    TEST_ASSERT_TRUE(r.warning && !r.beep_due); /* busy defer */
    r = sgp41_warn_step(&w2, 400, 0, true, false, 1000);
    TEST_ASSERT_TRUE(r.beep_due);
    /* cooldown=0: re-trigger edge beeps again, never per-sample */
    sgp41_warn_t w3;
    sgp41_warn_cfg_t cfg0 = {250, 100, true, 0};
    sgp41_warn_init(&w3, &cfg0);
    r = sgp41_warn_step(&w3, 300, 0, true, false, 0);
    TEST_ASSERT_TRUE(r.beep_due);
    sgp41_warn_beep_done(&w3, 0);
    r = sgp41_warn_step(&w3, 300, 0, true, false, 1000);
    TEST_ASSERT_FALSE(r.beep_due); /* still over, no per-sample beep */
    r = sgp41_warn_step(&w3, 100, 0, true, false, 2000);
    TEST_ASSERT_FALSE(r.warning);
    r = sgp41_warn_step(&w3, 300, 0, true, false, 3000);
    TEST_ASSERT_TRUE(r.warning && r.beep_due); /* re-trigger beeps */
}
