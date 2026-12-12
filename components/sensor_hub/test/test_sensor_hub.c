#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"

#include "system_types.h"
#include "board_bsp.h"
#include "env_sensors_drv.h"
#include "sensor_hub.h"
#include "sensor_snapshot.h"
#include <math.h>

static volatile uint32_t s_test_cb_count = 0;
static sensor_record_t   s_test_last_rec = {0};

static void test_on_sensor_record(const sensor_record_t *rec)
{
    if (rec != NULL) {
        s_test_last_rec = *rec;
        s_test_cb_count++;
    }
}

TEST_CASE("sensor_hub_get_date_yyyymmdd converts unix timestamp accurately", "[sensor_hub][phase4]")
{
    setenv("TZ", "CST-8", 1);
    tzset();

    /* 2026-11-19 00:00:00 CST (UTC+8) = 2026-11-18 16:00:00 UTC = 1795017600 */
    TEST_ASSERT_EQUAL_UINT32(20261119U, sensor_hub_get_date_yyyymmdd(1795017600U));

    /* 2024-02-29 12:00:00 CST (閏年測試) = 1709179200 */
    TEST_ASSERT_EQUAL_UINT32(20240229U, sensor_hub_get_date_yyyymmdd(1709179200U));

    /* 2026-01-01 00:30:00 CST (跨年邊界測試) = 1767198600 */
    TEST_ASSERT_EQUAL_UINT32(20260101U, sensor_hub_get_date_yyyymmdd(1767198600U));
}

TEST_CASE("env_sensors drivers validate NULL arguments safely", "[env_sensors][phase4]")
{
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, env_ds3231_get_time(NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, env_ds3231_set_time(NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, env_gy30_read_lux(NULL));
}

TEST_CASE("sensor_hub init and polling task produce valid CRC32 records", "[sensor_hub][phase4]")
{
    s_test_cb_count = 0;
    memset(&s_test_last_rec, 0, sizeof(s_test_last_rec));

    TEST_ASSERT_EQUAL(ESP_OK, sensor_hub_init(test_on_sensor_record));
    sensor_hub_set_intervals(1U, 1U, 2U);
    TEST_ASSERT_EQUAL(ESP_OK, sensor_hub_start_task());

    /* 等待至少一個歸檔週期（log=2s）完成 */
    vTaskDelay(pdMS_TO_TICKS(2300));

    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1U, s_test_cb_count);

    /* G-02: 32-Byte 紀錄 CRC32（前 28 bytes）且 seq 已配發 */
    TEST_ASSERT_TRUE(sensor_record_crc32_valid(&s_test_last_rec));

    /* 驗證 SHT41 旗標與降級數值一致性 */
    if ((s_test_last_rec.status_flags & REC_FLAG_SHT41_VALID) == 0U) {
        TEST_ASSERT_EQUAL_INT16(INVALID_TEMP_VALUE, s_test_last_rec.temperature);
        TEST_ASSERT_EQUAL_UINT16(INVALID_HUMI_VALUE, s_test_last_rec.humidity);
    } else {
        TEST_ASSERT_GREATER_OR_EQUAL_INT16(-400, s_test_last_rec.temperature);
        TEST_ASSERT_LESS_OR_EQUAL_INT16(800, s_test_last_rec.temperature);
        TEST_ASSERT_LESS_OR_EQUAL_UINT16(1000U, s_test_last_rec.humidity);
    }
}
TEST_CASE("G-02 seq wrap increments epoch and scan skips CRC failures", "[sensor_hub][g02]")
{
    sensor_record_t recs[3] = {0};
    for (int i = 0; i < 3; i++) {
        recs[i].timestamp = 1700000000U + (uint32_t)i;
        recs[i].seq_id = (uint16_t)(65534U + (uint32_t)i);
        sensor_record_set_epoch(&recs[i], 2U);
        sensor_record_finalize_crc32(&recs[i]);
    }
    recs[1].temperature ^= 0x55; /* 破壞 CRC：掃描須跳過 */
    seq_state_t st = {0};
    size_t skipped = 0;
    seq_state_init_from_scan(&st, recs, 3, NULL, &skipped);
    TEST_ASSERT_EQUAL_UINT32(1U, (uint32_t)skipped);
    uint32_t epoch = 0; uint16_t seq = 0;
    TEST_ASSERT_TRUE(seq_state_allocate(&st, &epoch, &seq));
    TEST_ASSERT_EQUAL_UINT32(3U, epoch); /* 65535 後 epoch+1, seq=0 */
    TEST_ASSERT_EQUAL_UINT16(0U, seq);
    synced_watermark_t lost = {.valid = false};
    TEST_ASSERT_FALSE(seq_record_is_synced(&recs[0], &lost));
    /* observe from epoch=0/next=0 must advance (seq-reuse regression) */
    seq_state_t st2 = {0};
    seq_state_init_from_scan(&st2, NULL, 0, NULL, NULL);
    sensor_record_t r5 = {0};
    r5.timestamp = 1700000000U; r5.seq_id = 5U;
    sensor_record_set_epoch(&r5, 0U);
    sensor_record_finalize_crc32(&r5);
    seq_state_observe_record(&st2, &r5);
    TEST_ASSERT_EQUAL_UINT16(6U, st2.next_seq);
}

TEST_CASE("T-01-05 live cache snapshot is readable", "[sensor_hub][t0105]")
{
    sensor_live_cache_t cache = {0};
    TEST_ASSERT_EQUAL(ESP_OK, sensor_hub_get_live_cache(&cache));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, sensor_hub_get_live_cache(NULL));
}

TEST_CASE("T-01-06 snapshot peak capture, atomic reset and CRC32", "[sensor_hub][t0106]")
{
    sensor_snapshot_state_t st = {0};
    sensor_live_cache_t cache = {0};
    cache.current_temp = 26.25f; cache.current_humi = 55.25f;
    cache.current_lux = 320U; cache.current_voc = 120U; cache.current_nox = 40U;
    cache.sensor_status_mask = SENSOR_STATUS_SHT41_VALID | SENSOR_STATUS_SGP41_VALID |
                               SENSOR_STATUS_GY30_VALID;
    sensor_snapshot_note_sgp41(&st, 450U, 90U, true);   /* in-window spike */
    sensor_snapshot_note_sgp41(&st, 500U, 500U, false); /* warmup: ignored */
    sensor_record_t rec = {0};
    TEST_ASSERT_TRUE(sensor_snapshot_build(&st, &cache, 1767225600U, true, &rec));
    TEST_ASSERT_EQUAL_UINT32(32U, (uint32_t)sizeof(rec));
    TEST_ASSERT_TRUE(sensor_record_crc32_valid(&rec));
    TEST_ASSERT_EQUAL_INT16(263, rec.temperature); /* 26.25 x10, half up */
    TEST_ASSERT_EQUAL_UINT16(553U, rec.humidity);
    TEST_ASSERT_EQUAL_UINT16(450U, rec.peak_voc);
    TEST_ASSERT_EQUAL_UINT16(120U, st.peak_voc); /* reset seeds current */
    TEST_ASSERT_EQUAL_UINT16(0U, rec.seq_id);
    TEST_ASSERT_TRUE(sensor_snapshot_build(&st, &cache, 1767225660U, true, &rec));
    TEST_ASSERT_EQUAL_UINT16(1U, rec.seq_id);     /* seq increments */
    TEST_ASSERT_EQUAL_UINT16(120U, rec.peak_voc); /* spike not carried over */
}

TEST_CASE("T-01-06 snapshot invalid channels never pin the peak", "[sensor_hub][t0106]")
{
    sensor_snapshot_state_t st = {0};
    sensor_live_cache_t cache = {0};
    cache.current_temp = NAN; cache.current_humi = 55.0f;
    cache.current_voc = INVALID_VOC_VALUE; cache.current_nox = INVALID_NOX_VALUE;
    cache.sensor_status_mask = SENSOR_STATUS_SHT41_VALID; /* SGP/GY30 invalid */
    sensor_record_t rec = {0};
    TEST_ASSERT_TRUE(sensor_snapshot_build(&st, &cache, 100U, true, &rec));
    TEST_ASSERT_EQUAL_INT16(INVALID_TEMP_VALUE, rec.temperature);
    TEST_ASSERT_EQUAL_UINT16(INVALID_HUMI_VALUE, rec.humidity);
    TEST_ASSERT_EQUAL_UINT16(INVALID_VOC_VALUE, rec.voc_index);
    TEST_ASSERT_EQUAL_UINT16(INVALID_VOC_VALUE, rec.peak_voc);
    TEST_ASSERT_EQUAL_UINT32(0U, rec.timestamp); /* unsynced epoch floor */
    TEST_ASSERT_EQUAL_UINT16(0U, rec.status_flags);
    TEST_ASSERT_FALSE(st.peak_valid); /* not seeded with 0xFFFF */
    TEST_ASSERT_FALSE(sensor_snapshot_build(&st, &cache, 1767225600U, true, NULL));
    TEST_ASSERT_EQUAL_UINT16(1U, st.seq.next_seq); /* NULL consumed no seq */
}
