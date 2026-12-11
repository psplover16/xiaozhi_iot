#include "unity.h"
#include "web_dashboard_core.h"
#include <string.h>

/* T-05-05: /api/status JSON assembly (pure builder). */

static web_dashboard_data_t sample(void)
{
    web_dashboard_data_t d = {0};
    d.sht41_valid = true;
    d.temp_c = 26.5f;
    d.humi_pct = 55.0f;
    d.gy30_valid = true;
    d.lux = 320;
    d.sgp41_valid = true;
    d.voc_index = 120;
    d.nox_index = 15;
    strcpy(d.ip, "192.168.1.100");
    d.rssi_valid = true;
    d.rssi = -62;
    d.eeprom_count = 154;
    d.sd_mounted = true;
    d.sd_free_mb = 14200;
    d.sync_pending = 7;
    strcpy(d.device_id, "xiaozhi-aabbccddeeff");
    return d;
}

TEST_CASE("T-05-05 dashboard JSON full fields", "[net_manager]")
{
    web_dashboard_data_t d = sample();
    char json[512];
    int n = web_dashboard_build_json(&d, json, sizeof(json));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_STRING(
        "{\"temp\":26.5,\"humi\":55.0,\"lux\":320,\"voc\":120,\"nox\":15,"
        "\"sgp41_warn\":false,\"sgp41_warmup\":false,\"sgp41_valid\":true,"
        "\"sht41_valid\":true,\"gy30_valid\":true,"
        "\"ip\":\"192.168.1.100\",\"rssi\":-62,"
        "\"eeprom_pct\":15,\"eeprom_count\":154,"
        "\"sd_free_mb\":14200,\"sd_mounted\":true,\"sync_pending\":7,"
        "\"device_id\":\"xiaozhi-aabbccddeeff\"}",
        json);
}

TEST_CASE("T-05-05 warmup/invalid emit null, never fake values",
          "[net_manager]")
{
    web_dashboard_data_t d = sample();
    d.sgp41_warmup = true;
    d.sgp41_valid = false;
    d.sht41_valid = false;
    d.gy30_valid = false;
    d.rssi_valid = false;
    d.ip[0] = '\0';
    d.sd_mounted = false;
    d.sd_free_mb = 0;
    char json[512];
    TEST_ASSERT_TRUE(web_dashboard_build_json(&d, json, sizeof(json)) > 0);
    TEST_ASSERT_NOT_NULL(strstr(json, "\"temp\":null"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"humi\":null"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"lux\":null"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"voc\":null"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"nox\":null"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"sgp41_warmup\":true"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"rssi\":null"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"ip\":\"\""));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"sd_mounted\":false"));
    /* warn state passes through even while values are null */
    d.sgp41_warn = true;
    TEST_ASSERT_TRUE(web_dashboard_build_json(&d, json, sizeof(json)) > 0);
    TEST_ASSERT_NOT_NULL(strstr(json, "\"sgp41_warn\":true"));
}

TEST_CASE("T-05-05 eeprom pct and small buffer", "[net_manager]")
{
    TEST_ASSERT_EQUAL_UINT(0, web_dashboard_eeprom_pct(0));
    TEST_ASSERT_EQUAL_UINT(15, web_dashboard_eeprom_pct(154));
    TEST_ASSERT_EQUAL_UINT(50, web_dashboard_eeprom_pct(512));
    TEST_ASSERT_EQUAL_UINT(100, web_dashboard_eeprom_pct(1024));
    TEST_ASSERT_EQUAL_UINT(100, web_dashboard_eeprom_pct(2000));
    web_dashboard_data_t d = sample();
    char tiny[16];
    TEST_ASSERT_EQUAL_INT(-1, web_dashboard_build_json(&d, tiny, sizeof(tiny)));
    TEST_ASSERT_EQUAL_INT(-1, web_dashboard_build_json(NULL, tiny, sizeof(tiny)));
}
