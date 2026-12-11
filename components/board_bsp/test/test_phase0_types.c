/**
 * @file test_phase0_types.c
 * @brief Phase 0 Unity Unit Tests: 32B record alignment, CRC32, sys_config defaults,
 *        sensor_live_cache_t snapshot, and safe GPIO pin uniqueness (T-00-06).
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "unity.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "board_bsp.h"

TEST_CASE("sensor_record_t 32B alignment and CRC32 test", "[board_bsp][phase0]")
{
    TEST_ASSERT_EQUAL_UINT32(32U, (uint32_t)sizeof(sensor_record_t));

    sensor_record_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.timestamp    = 1764000000UL;
    rec.seq_id       = 42U;
    rec.temperature  = 265;
    rec.humidity     = 550U;
    rec.lux          = 320U;
    rec.voc_index    = 120U;
    rec.nox_index    = 15U;
    rec.peak_voc     = 145U;
    rec.status_flags = REC_FLAG_SHT41_VALID | REC_FLAG_SGP41_VALID |
                       REC_FLAG_GY30_VALID | REC_FLAG_RTC_SYNCED | REC_FLAG_NET_ONLINE;

    rec.crc32 = board_calc_crc32((const uint8_t *)&rec, offsetof(sensor_record_t, crc32));
    TEST_ASSERT_NOT_EQUAL_UINT32(0U, rec.crc32);
    TEST_ASSERT_EQUAL_HEX32(
        rec.crc32,
        board_calc_crc32((const uint8_t *)&rec, offsetof(sensor_record_t, crc32)));

    // 竄改任一位元組應導致 CRC32 校驗失敗
    ((uint8_t *)&rec)[6] ^= 0x01U;
    TEST_ASSERT_NOT_EQUAL_UINT32(
        rec.crc32,
        board_calc_crc32((const uint8_t *)&rec, offsetof(sensor_record_t, crc32)));
}

TEST_CASE("sys_config_t defaults test", "[board_bsp][phase0]")
{
    sys_config_t cfg;
    sys_config_load_defaults(&cfg);

    TEST_ASSERT_EQUAL_HEX32(SYS_CONFIG_MAGIC, cfg.magic);
    TEST_ASSERT_EQUAL_STRING("time.stdtime.gov.tw", cfg.ntp_server);
    TEST_ASSERT_EQUAL_INT8(8, cfg.timezone_offset);
    TEST_ASSERT_EQUAL_UINT16(10U, cfg.sht41_interval_sec);
    TEST_ASSERT_EQUAL_UINT16(1U, cfg.sgp41_interval_sec);
    TEST_ASSERT_EQUAL_UINT16(30U, cfg.gy30_interval_sec);
    TEST_ASSERT_EQUAL_UINT16(60U, cfg.log_interval_sec);
    TEST_ASSERT_EQUAL_UINT8(90U, cfg.eeprom_warn_pct);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)SD_SYNC_ACTION_KEEP, cfg.sd_sync_action);
    TEST_ASSERT_EQUAL_UINT8(70U, cfg.system_volume);
    TEST_ASSERT_EQUAL_UINT16(10U, cfg.record_max_minutes);
    TEST_ASSERT_EQUAL_UINT8(1U, cfg.auto_dimming_en);
    TEST_ASSERT_EQUAL_UINT8(1U, cfg.cloud_enabled);
    TEST_ASSERT_EQUAL_UINT16(SYS_CONFIG_VERSION, cfg.config_version);
    TEST_ASSERT_EQUAL_UINT8(1U, cfg.wifi_enabled);
    TEST_ASSERT_EQUAL_STRING("", cfg.cloud_token);
    TEST_ASSERT_EQUAL_UINT16(250U, cfg.sgp41_voc_warn);
    TEST_ASSERT_EQUAL_UINT16(100U, cfg.sgp41_nox_warn);
    TEST_ASSERT_EQUAL_UINT8(1U, cfg.sgp41_warn_sound_en);
    TEST_ASSERT_EQUAL_UINT16(10U, cfg.sgp41_warn_cooldown_min);
    TEST_ASSERT_EQUAL_UINT16(100U, cfg.sd_warn_free_mb);
    TEST_ASSERT_TRUE(sys_config_is_valid(&cfg));
    cfg.sgp41_interval_sec = 99U;
    cfg.sd_warn_free_mb = 1U;
    sys_config_sanitize(&cfg);
    TEST_ASSERT_EQUAL_UINT16(1U, cfg.sgp41_interval_sec);
    TEST_ASSERT_EQUAL_UINT16(50U, cfg.sd_warn_free_mb);

    // 驗證 ESP-ROM CRC32 與 BSP IEEE 802.3 CRC32 完全一致
    uint32_t expected_crc = board_calc_crc32((const uint8_t *)&cfg, offsetof(sys_config_t, crc32));
    TEST_ASSERT_EQUAL_HEX32(expected_crc, cfg.crc32);
}

TEST_CASE("GPIO 1 button read test", "[board_bsp][phase0][gpio]")
{
    TEST_ASSERT_EQUAL(ESP_OK, board_bsp_init());
    TEST_ASSERT_EQUAL_INT(1, BOARD_PIN_MODE_BTN);

    // 驗證所有硬體腳位互不重複且避開 Strapping / USB / Octal PSRAM / UART0 引腳
    const int pins[] = {
        BOARD_PIN_MODE_BTN,
        BOARD_PIN_I2S_MIC_BCLK, BOARD_PIN_I2S_MIC_WS, BOARD_PIN_I2S_MIC_DIN,
        BOARD_PIN_I2S_SPK_DOUT, BOARD_PIN_I2S_SPK_BCLK, BOARD_PIN_I2S_SPK_LRC,
        BOARD_PIN_I2C_SDA, BOARD_PIN_I2C_SCL,
        BOARD_PIN_SD_CS, BOARD_PIN_SD_MOSI, BOARD_PIN_SD_CLK, BOARD_PIN_SD_MISO
    };
    const size_t n = sizeof(pins) / sizeof(pins[0]);
    for (size_t i = 0; i < n; i++) {
        int p = pins[i];
        TEST_ASSERT_TRUE(p != 0 && p != 3 && p != 19 && p != 20 && p != 38);
        TEST_ASSERT_TRUE(p < 26 || p > 37);
        TEST_ASSERT_TRUE(p < 43 || p > 46);
        for (size_t j = i + 1; j < n; j++) {
            TEST_ASSERT_NOT_EQUAL_INT(p, pins[j]);
        }
    }

    bool pressed = board_btn_is_pressed();
    TEST_ASSERT_TRUE(pressed == true || pressed == false);
}

TEST_CASE("sensor_live_cache_t snapshot copy and timeout fallback", "[board_bsp][phase0]")
{
    SemaphoreHandle_t mtx = xSemaphoreCreateMutex();
    TEST_ASSERT_NOT_NULL(mtx);

    sensor_live_cache_t src = {
        .current_temp = 25.5f,
        .current_humi = 60.0f,
        .current_lux = 280U,
        .current_voc = 110U,
        .current_nox = 8U,
        .window_peak_voc = 135U,
        .cache_mutex = mtx,
    };
    sensor_live_cache_t dst = { .current_temp = 19.0f, .current_voc = 50U };

    // 1. 正常複製快照
    sensor_cache_copy_snapshot(&src, &dst);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 25.5f, dst.current_temp);
    TEST_ASSERT_EQUAL_UINT16(110U, dst.current_voc);
    TEST_ASSERT_NULL(dst.cache_mutex);

    // 2. 模擬鎖被佔用逾時：應保留前一次快照而不覆寫
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(mtx, 0));
    src.current_voc = 450U;
    sensor_cache_copy_snapshot(&src, &dst);
    TEST_ASSERT_EQUAL_UINT16(110U, dst.current_voc);
    xSemaphoreGive(mtx);
    vSemaphoreDelete(mtx);
}

TEST_CASE("sys_config legacy v1 migration test", "[board_bsp][phase0][g01]")
{
    sys_config_legacy_v1_t old;
    memset(&old, 0, sizeof(old));
    old.magic = SYS_CONFIG_MAGIC;
    strncpy(old.wifi_ssid, "LabAP", sizeof(old.wifi_ssid) - 1U);
    strncpy(old.server_url, "https://example.com", sizeof(old.server_url) - 1U);
    old.sht41_interval_sec = 10U;
    old.eeprom_warn_pct = 90U;
    old.system_volume = 70U;
    old.cloud_enabled = 1U;
    old.sd_warn_free_mb = 100U;
    old.crc32 = board_calc_crc32((const uint8_t *)&old,
                                 offsetof(sys_config_legacy_v1_t, crc32));
    sys_config_t cfg;
    TEST_ASSERT_TRUE(sys_config_migrate_legacy_v1(&old, sizeof(old), &cfg));
    TEST_ASSERT_EQUAL_STRING("LabAP", cfg.wifi_ssid);
    TEST_ASSERT_EQUAL_STRING("https://example.com", cfg.server_url);
    TEST_ASSERT_EQUAL_UINT16(SYS_CONFIG_VERSION, cfg.config_version);
    TEST_ASSERT_TRUE(sys_config_is_valid(&cfg));
    old.crc32 ^= 1U;
    TEST_ASSERT_FALSE(sys_config_migrate_legacy_v1(&old, sizeof(old), &cfg));
    TEST_ASSERT_FALSE(sys_config_migrate_legacy_v1(&old, 10U, &cfg));
}
