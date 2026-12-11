#include "unity.h"
#include "net_manager.h"
#include "web_config_core.h"
#include <string.h>
#include <stdio.h>

/* T-05-03: full Web form apply + backend validation (pure logic). */

static sys_config_t defaults(void)
{
    sys_config_t cfg;
    sys_config_load_defaults(&cfg);
    strcpy(cfg.wifi_ssid, "HomeAP");
    strcpy(cfg.wifi_pass, "old-password");
    strcpy(cfg.server_url, "http://192.168.1.100:8080");
    strcpy(cfg.cloud_token, "old-token-123");
    return cfg;
}

TEST_CASE("T-05-03 full form applies every field, SGP41 forced 1s",
          "[net_manager]")
{
    sys_config_t cfg = defaults();
    char err[96];
    const char *body =
        "wifi_ssid=NewAP&wifi_pass=new-password-9"
        "&server_url=https%3A%2F%2Fexample.com%3A8443%2Fapi%2F"
        "&cloud_token=tok_ABC-123&cloud_enabled=0&wifi_enabled=1"
        "&ntp_server=pool.ntp.org&timezone_offset=-5"
        "&sht41_interval_sec=20&sgp41_interval_sec=60"
        "&gy30_interval_sec=45&log_interval_sec=120"
        "&eeprom_warn_pct=80&sd_sync_action=0&sd_warn_free_mb=200"
        "&system_volume=55&record_max_minutes=3&auto_dimming_en=0"
        "&sgp41_voc_warn=300&sgp41_nox_warn=150"
        "&sgp41_warn_sound_en=0&sgp41_warn_cooldown_min=30"
        "&psram_window_hours=12";
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(body, &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("NewAP", cfg.wifi_ssid);
    TEST_ASSERT_EQUAL_STRING("new-password-9", cfg.wifi_pass);
    /* trailing slash normalized for G-06A endpoint append */
    TEST_ASSERT_EQUAL_STRING("https://example.com:8443/api", cfg.server_url);
    TEST_ASSERT_EQUAL_STRING("tok_ABC-123", cfg.cloud_token);
    TEST_ASSERT_EQUAL_UINT8(0, cfg.cloud_enabled);
    TEST_ASSERT_EQUAL_UINT8(1, cfg.wifi_enabled);
    TEST_ASSERT_EQUAL_STRING("pool.ntp.org", cfg.ntp_server);
    TEST_ASSERT_EQUAL_INT8(-5, cfg.timezone_offset);
    TEST_ASSERT_EQUAL_UINT16(20, cfg.sht41_interval_sec);
    TEST_ASSERT_EQUAL_UINT16(20, cfg.sample_interval_sec);
    TEST_ASSERT_EQUAL_UINT16(1, cfg.sgp41_interval_sec); /* tamper ignored */
    TEST_ASSERT_EQUAL_UINT16(45, cfg.gy30_interval_sec);
    TEST_ASSERT_EQUAL_UINT16(120, cfg.log_interval_sec);
    TEST_ASSERT_EQUAL_UINT8(80, cfg.eeprom_warn_pct);
    TEST_ASSERT_EQUAL_UINT8(0, cfg.sd_sync_action);
    TEST_ASSERT_EQUAL_UINT16(200, cfg.sd_warn_free_mb);
    TEST_ASSERT_EQUAL_UINT8(55, cfg.system_volume);
    TEST_ASSERT_EQUAL_UINT16(3, cfg.record_max_minutes);
    TEST_ASSERT_EQUAL_UINT8(0, cfg.auto_dimming_en);
    TEST_ASSERT_EQUAL_UINT16(300, cfg.sgp41_voc_warn);
    TEST_ASSERT_EQUAL_UINT16(150, cfg.sgp41_nox_warn);
    TEST_ASSERT_EQUAL_UINT8(0, cfg.sgp41_warn_sound_en);
    TEST_ASSERT_EQUAL_UINT16(30, cfg.sgp41_warn_cooldown_min);
    TEST_ASSERT_EQUAL_UINT8(12, cfg.psram_window_hours);
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_config_validate(&cfg, err, sizeof(err)));
}

TEST_CASE("T-05-03 absent fields keep values, empty secrets keep",
          "[net_manager]")
{
    sys_config_t cfg = defaults();
    char err[96];
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "wifi_pass=&cloud_token=&system_volume=10", &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("old-password", cfg.wifi_pass);
    TEST_ASSERT_EQUAL_STRING("old-token-123", cfg.cloud_token);
    TEST_ASSERT_EQUAL_STRING("HomeAP", cfg.wifi_ssid);
    TEST_ASSERT_EQUAL_UINT8(10, cfg.system_volume);
    /* legacy sample_interval_sec still aliases SHT41 */
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "sample_interval_sec=33", &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_UINT16(33, cfg.sht41_interval_sec);
}

TEST_CASE("T-05-03 malformed/out-of-range submissions rejected",
          "[net_manager]")
{
    char err[96];
    const char *bad[] = {
        "sht41_interval_sec=4", "sht41_interval_sec=3601",
        "sht41_interval_sec=abc", "sht41_interval_sec=10x",
        "sht41_interval_sec=", "gy30_interval_sec=-5",
        "log_interval_sec=9", "eeprom_warn_pct=96",
        "sd_warn_free_mb=49", "sd_warn_free_mb=1001",
        "system_volume=101", "record_max_minutes=0",
        "record_max_minutes=121", "sgp41_voc_warn=0",
        "sgp41_nox_warn=501", "sgp41_warn_cooldown_min=1441",
        "timezone_offset=15", "timezone_offset=-13",
        "cloud_enabled=2", "sd_sync_action=2",
        "psram_window_hours=25",
        "server_url=ws%3A%2F%2Fexample.com",
        "server_url=wss%3A%2F%2Fexample.com",
        "server_url=ftp%3A%2F%2Fexample.com",
        "server_url=http%3A%2F%2F",
        "server_url=http%3A%2F%2Fuser%40example.com",
        "ntp_server=bad%20host", "ntp_server=",
        "cloud_token=has%20space",
        "wifi_ssid=12345678901234567890123456789012", /* 32 chars */
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        sys_config_t cfg = defaults();
        esp_err_t e = web_form_apply(bad[i], &cfg, err, sizeof(err));
        if (e == ESP_OK) {
            e = web_config_validate(&cfg, err, sizeof(err));
        }
        TEST_ASSERT_NOT_EQUAL(ESP_OK, e);
    }
    /* short Wi-Fi password rejected by validate (8~63) */
    sys_config_t cfg = defaults();
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "wifi_pass=short", &cfg, err, sizeof(err)));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, web_config_validate(&cfg, err, sizeof(err)));
    /* empty Base URL is allowed (cloud unconfigured, no upload) */
    cfg = defaults();
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "server_url=", &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_config_validate(&cfg, err, sizeof(err)));
}

TEST_CASE("T-05-03 base URL scheme gate (http/https only)", "[net_manager]")
{
    TEST_ASSERT_TRUE(web_base_url_valid(""));
    TEST_ASSERT_TRUE(web_base_url_valid("http://192.168.1.100:8080"));
    TEST_ASSERT_TRUE(web_base_url_valid("https://example.com/api"));
    TEST_ASSERT_FALSE(web_base_url_valid("ws://example.com"));
    TEST_ASSERT_FALSE(web_base_url_valid("wss://example.com"));
    TEST_ASSERT_FALSE(web_base_url_valid("example.com"));
    TEST_ASSERT_FALSE(web_base_url_valid("http://"));
    TEST_ASSERT_FALSE(web_base_url_valid("http://exa mple.com"));
    TEST_ASSERT_FALSE(web_base_url_valid("http://example.com:abc"));
    TEST_ASSERT_FALSE(web_base_url_valid("http://example.com?x=1"));
}

TEST_CASE("T-05-04 mask/empty keep, clear erases, new overwrites",
          "[net_manager]")
{
    char err[96];
    sys_config_t cfg = defaults();
    /* mask values (as a UI might resubmit) keep both secrets */
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "wifi_pass=********&cloud_token=************", &cfg, err,
        sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("old-password", cfg.wifi_pass);
    TEST_ASSERT_EQUAL_STRING("old-token-123", cfg.cloud_token);
    /* explicit clear erases; has_* flags then report false */
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "clear_token=1&clear_wifi_pass=1", &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("", cfg.cloud_token);
    TEST_ASSERT_EQUAL_STRING("", cfg.wifi_pass);
    char json[1024];
    TEST_ASSERT_TRUE(web_config_build_json(&cfg, "xiaozhi-aabbccddeeff", json, sizeof(json)) > 0);
    TEST_ASSERT_NOT_NULL(strstr(json, "\"has_token\":false"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"has_pass\":false"));
    /* clear + new value together is ambiguous -> rejected */
    cfg = defaults();
    TEST_ASSERT_NOT_EQUAL(ESP_OK, web_form_apply(
        "clear_token=1&cloud_token=new-token", &cfg, err, sizeof(err)));
    /* clear flag with mask value still clears */
    cfg = defaults();
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "clear_token=1&cloud_token=********", &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("", cfg.cloud_token);
    /* malformed clear flag rejected */
    cfg = defaults();
    TEST_ASSERT_NOT_EQUAL(ESP_OK, web_form_apply(
        "clear_token=yes", &cfg, err, sizeof(err)));
}

TEST_CASE("T-05-04 /config JSON never contains secret plaintext",
          "[net_manager]")
{
    sys_config_t cfg = defaults();
    char json[1024];
    int n = web_config_build_json(&cfg, "xiaozhi-aabbccddeeff", json, sizeof(json));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_NULL(strstr(json, "old-password"));
    TEST_ASSERT_NULL(strstr(json, "old-token-123"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"has_pass\":true"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"has_token\":true"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"device_id\":\"xiaozhi-aabbccddeeff\""));
    /* too-small buffer reported, not truncated silently */
    char tiny[16];
    TEST_ASSERT_EQUAL_INT(-1, web_config_build_json(&cfg, "xiaozhi-aabbccddeeff", tiny, sizeof(tiny)));
}

/* G-10 audit gaps: host/port strictness, overlong truncation, encoded
 * NUL/control chars, Token length boundary, warning-field boundaries. */
TEST_CASE("G-10 base URL host/port strictness", "[net_manager]")
{
    TEST_ASSERT_TRUE(web_base_url_valid("http://localhost:8080/api/"));
    TEST_ASSERT_TRUE(web_base_url_valid("https://example.com:65535"));
    TEST_ASSERT_FALSE(web_base_url_valid("http://example.com:0"));
    TEST_ASSERT_FALSE(web_base_url_valid("http://example.com:65536"));
    TEST_ASSERT_FALSE(web_base_url_valid("http://example.com:99999"));
    TEST_ASSERT_FALSE(web_base_url_valid("http://."));
    TEST_ASSERT_FALSE(web_base_url_valid("http://-.-"));
    TEST_ASSERT_FALSE(web_base_url_valid("http://example.com-/"));
    TEST_ASSERT_FALSE(web_base_url_valid("http://[::1]:8080")); /* no IPv6 */
    TEST_ASSERT_FALSE(web_base_url_valid("http://example.com/#frag"));
}

TEST_CASE("G-10 overlong/control submissions rejected, not truncated",
          "[net_manager]")
{
    char err[96];
    const char *bad[] = {
        /* 40 leading zeros would truncate-parse as 0 without the guard */
        "system_volume=0000000000000000000000000000000000000100",
        "sgp41_voc_warn=0000000000000000000000000000000000000250",
        "cloud_enabled=10000000000000000000",
        "timezone_offset=0000000000000008",
        "clear_token=10000000000000000000",
        "wifi_ssid=abc%00def",       /* encoded NUL truncation */
        "wifi_ssid=abc%0Adef",       /* decoded control char */
        "server_url=http%3A%2F%2Fexample.com%00.evil.com",
        "ntp_server=pool%00.ntp.org",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        sys_config_t cfg = defaults();
        esp_err_t e = web_form_apply(bad[i], &cfg, err, sizeof(err));
        if (e == ESP_OK) e = web_config_validate(&cfg, err, sizeof(err));
        TEST_ASSERT_NOT_EQUAL(ESP_OK, e);
    }
    /* Token boundary: 127 chars accepted, 128 rejected (char[128]) */
    char body[192];
    char tok[160];
    memset(tok, 'a', 127); tok[127] = '\0';
    snprintf(body, sizeof(body), "cloud_token=%s", tok);
    sys_config_t cfg = defaults();
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(body, &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_config_validate(&cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_UINT(127U, (unsigned)strlen(cfg.cloud_token));
    memset(tok, 'a', 128); tok[128] = '\0';
    snprintf(body, sizeof(body), "cloud_token=%s", tok);
    cfg = defaults();
    TEST_ASSERT_NOT_EQUAL(ESP_OK, web_form_apply(body, &cfg, err, sizeof(err)));
}

TEST_CASE("G-10 warning fields boundaries + bool second gate",
          "[net_manager]")
{
    char err[96];
    sys_config_t cfg = defaults();
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "sgp41_voc_warn=1&sgp41_nox_warn=500&sgp41_warn_cooldown_min=0",
        &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_config_validate(&cfg, err, sizeof(err)));
    cfg = defaults();
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "sgp41_voc_warn=500&sgp41_nox_warn=1&sgp41_warn_cooldown_min=1440",
        &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_config_validate(&cfg, err, sizeof(err)));
    /* Non-form caller with bool=2 is rejected by validate, not clamped */
    cfg.sgp41_warn_sound_en = 2;
    TEST_ASSERT_NOT_EQUAL(ESP_OK, web_config_validate(&cfg, err, sizeof(err)));
    cfg = defaults();
    cfg.cloud_enabled = 7;
    TEST_ASSERT_NOT_EQUAL(ESP_OK, web_config_validate(&cfg, err, sizeof(err)));
    /* SGP41 tamper variants all forced to 1 */
    cfg = defaults();
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "sgp41_interval_sec=0", &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_UINT16(1, cfg.sgp41_interval_sec);
    TEST_ASSERT_EQUAL_INT(ESP_OK, web_form_apply(
        "sgp41_interval_sec=99999", &cfg, err, sizeof(err)));
    TEST_ASSERT_EQUAL_UINT16(1, cfg.sgp41_interval_sec);
}
