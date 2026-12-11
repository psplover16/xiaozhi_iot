/* T-01-07: mock-injection tests for the sensor hub core. Mock
 * drivers feed scripted values through sensor_hub_core_tick(),
 * the same logic sensor_hub.c runs on Core 0 (records: CRC32). */
#include <math.h>
#include <string.h>
#include "unity.h"
#include "system_types.h"
#include "sensor_hub_core.h"
#include "sgp41.h"

typedef struct {
    int sht_calls, gy_calls, sgp_calls;
    bool sht_ok, gy_ok, sgp_ok, voc_from_comp;
    float sht_temp, sht_humi; uint16_t lux; /* scripted outputs */
    int32_t base_voc, base_nox, spike_voc;
    int spike_call;                 /* 1-based SGP41 call, 0=none */
    float comp_temp, comp_humi;     /* compensation SGP41 received */
    int32_t last_voc;
} mock_t;

static bool mock_sht41(void *ctx, float *t, float *h)
{
    mock_t *m = ctx; m->sht_calls++;
    if (!m->sht_ok) return false;
    *t = m->sht_temp; *h = m->sht_humi; return true;
}
static bool mock_gy30(void *ctx, uint16_t *lux)
{
    mock_t *m = ctx; m->gy_calls++;
    if (!m->gy_ok) return false;
    *lux = m->lux; return true;
}
static bool mock_sgp41(void *ctx, float ct, float ch, int32_t *voc, int32_t *nox)
{
    mock_t *m = ctx; m->sgp_calls++;
    m->comp_temp = ct; m->comp_humi = ch;
    if (!m->sgp_ok) return false;
    if (m->voc_from_comp) { /* output derived from compensation ticks */
        uint16_t th = 0, tt = 0;
        sgp41_compensation_ticks(ct, ch, &th, &tt);
        *voc = (int32_t)(th >> 8) + (int32_t)(tt >> 9);
    } else {
        *voc = (m->sgp_calls == m->spike_call) ? m->spike_voc : m->base_voc;
    }
    *nox = m->base_nox; m->last_voc = *voc; return true;
}
static sensor_hub_drivers_t mock_drv(mock_t *m)
{
    sensor_hub_drivers_t d = {mock_sht41, mock_gy30, mock_sgp41, m}; return d;
}
static mock_t mock_ok(void)
{
    mock_t m = {.sht_ok = true, .gy_ok = true, .sgp_ok = true,
                .sht_temp = 25.0f, .sht_humi = 50.0f, .lux = 300U,
                .base_voc = 100, .base_nox = 10};
    return m;
}

TEST_CASE("T-01-07 mock SHT41 change drives SGP41 compensation", "[sensor_hub][t0107]")
{
    sensor_hub_core_t core = {0};
    sensor_hub_core_init(&core, 1U, 100U, 100U);
    mock_t m = mock_ok(); m.voc_from_comp = true;
    sensor_hub_drivers_t drv = mock_drv(&m);

    m.sht_temp = 20.0f; m.sht_humi = 40.0f;
    sensor_hub_core_tick(&core, &drv, 1000U);
    TEST_ASSERT_EQUAL_FLOAT(20.0f, m.comp_temp); /* fresh sample, same tick */
    TEST_ASSERT_EQUAL_FLOAT(40.0f, m.comp_humi);
    int32_t voc_cool_dry = m.last_voc;
    TEST_ASSERT_EQUAL_UINT16((uint16_t)voc_cool_dry, core.cache.current_voc);

    m.sht_temp = 30.0f; m.sht_humi = 80.0f;
    sensor_hub_core_tick(&core, &drv, 1001U);
    TEST_ASSERT_EQUAL_FLOAT(30.0f, m.comp_temp); /* changed in sync */
    TEST_ASSERT_EQUAL_FLOAT(80.0f, m.comp_humi);
    TEST_ASSERT_NOT_EQUAL(voc_cool_dry, m.last_voc);
    TEST_ASSERT_GREATER_THAN(voc_cool_dry, m.last_voc);

    m.sht_ok = false; /* failure: flag cleared, defaults compensate */
    sensor_hub_core_tick(&core, &drv, 1002U);
    TEST_ASSERT_EQUAL_FLOAT(SGP41_DEFAULT_COMP_TEMP_C, m.comp_temp);
    TEST_ASSERT_EQUAL_FLOAT(SGP41_DEFAULT_COMP_HUMI_RH, m.comp_humi);
    TEST_ASSERT_FALSE(core.cache.sensor_status_mask & SENSOR_STATUS_SHT41_VALID);
    TEST_ASSERT_EQUAL_FLOAT(30.0f, core.cache.current_temp); /* retained */

    uint16_t th = 0, tt = 0; /* ticks: datasheet scaling + fallback */
    sgp41_compensation_ticks(25.0f, 50.0f, &th, &tt);
    TEST_ASSERT_EQUAL_UINT16(32768U, th);
    TEST_ASSERT_EQUAL_UINT16(26214U, tt);
    uint16_t th2 = 0, tt2 = 0;
    sgp41_compensation_ticks(NAN, 200.0f, &th2, &tt2);
    TEST_ASSERT_EQUAL_UINT16(th, th2);
    TEST_ASSERT_EQUAL_UINT16(tt, tt2);
    sgp41_compensation_ticks(30.0f, 80.0f, &th2, &tt2);
    TEST_ASSERT_GREATER_THAN(th, th2);
    TEST_ASSERT_GREATER_THAN(tt, tt2);
}

TEST_CASE("T-01-07 schedule: SGP41 1s, SHT41/GY30/log per config", "[sensor_hub][t0107]")
{
    TEST_ASSERT_EQUAL_UINT32(SENSOR_HUB_DUE_SHT41 | SENSOR_HUB_DUE_SGP41 |
                             SENSOR_HUB_DUE_GY30, sensor_hub_schedule(0, 10, 30, 60));
    TEST_ASSERT_EQUAL_UINT32(SENSOR_HUB_DUE_SGP41, sensor_hub_schedule(1, 10, 30, 60));
    TEST_ASSERT_TRUE(sensor_hub_schedule(10, 10, 30, 60) & SENSOR_HUB_DUE_SHT41);
    TEST_ASSERT_TRUE(sensor_hub_schedule(30, 10, 30, 60) & SENSOR_HUB_DUE_GY30);
    TEST_ASSERT_TRUE(sensor_hub_schedule(59, 10, 30, 60) & SENSOR_HUB_DUE_LOG);
    TEST_ASSERT_FALSE(sensor_hub_schedule(58, 10, 30, 60) & SENSOR_HUB_DUE_LOG);
    /* zero intervals fall back to defaults, SGP41 still every tick */
    TEST_ASSERT_EQUAL_UINT32(sensor_hub_schedule(0, 10, 30, 60),
                             sensor_hub_schedule(0, 0, 0, 0));

    sensor_hub_core_t core = {0};
    sensor_hub_core_init(&core, 10U, 30U, 60U);
    mock_t m = mock_ok(); m.spike_call = 51; m.spike_voc = 450;
    sensor_hub_drivers_t drv = mock_drv(&m);
    int log_due = 0;
    for (uint32_t tick = 0; tick < 60U; tick++) {
        if (tick == 9U) { m.base_voc = 500; }  /* warmup spike: no peak */
        if (tick == 10U) { m.base_voc = 100; }
        uint32_t due = sensor_hub_core_tick(&core, &drv, 2000U + tick);
        if (due & SENSOR_HUB_DUE_LOG) log_due++;
        if (tick == 0U) {
            TEST_ASSERT_TRUE(core.cache.sensor_status_mask & SENSOR_STATUS_SGP41_WARMUP);
            TEST_ASSERT_FALSE(core.cache.sensor_status_mask & SENSOR_STATUS_SGP41_VALID);
        }
        if (tick == 45U) /* 46th sample: warmup over */
            TEST_ASSERT_TRUE(core.cache.sensor_status_mask & SENSOR_STATUS_SGP41_VALID);
    }
    TEST_ASSERT_EQUAL_INT(6, m.sht_calls);
    TEST_ASSERT_EQUAL_INT(60, m.sgp_calls); /* fixed 1 s */
    TEST_ASSERT_EQUAL_INT(2, m.gy_calls);
    TEST_ASSERT_EQUAL_INT(1, log_due);

    sensor_record_t rec = {0}; /* peak captures post-warmup spike only */
    TEST_ASSERT_TRUE(sensor_hub_core_build_record(&core, 1767225600U, true, &rec));
    TEST_ASSERT_EQUAL_UINT16(450U, rec.peak_voc);
    TEST_ASSERT_EQUAL_UINT16(100U, rec.voc_index);
    TEST_ASSERT_EQUAL_UINT16(0U, rec.seq_id);
    TEST_ASSERT_TRUE(sensor_record_crc32_valid(&rec));
    TEST_ASSERT_TRUE(sensor_hub_core_build_record(&core, 1767225660U, true, &rec));
    TEST_ASSERT_EQUAL_UINT16(100U, rec.peak_voc); /* window reset to current */
    TEST_ASSERT_EQUAL_UINT16(1U, rec.seq_id);
}

TEST_CASE("T-01-07 invalid flags and seq continuation from scan", "[sensor_hub][t0107]")
{
    sensor_record_t scan[2] = {0};
    for (int i = 0; i < 2; i++) {
        scan[i].timestamp = 1767225600U + (uint32_t)i * 60U;
        scan[i].seq_id = (uint16_t)(41 + i);
        sensor_record_set_epoch(&scan[i], 1U);
        sensor_record_finalize_crc32(&scan[i]);
    }
    sensor_hub_core_t core = {0};
    sensor_hub_core_init(&core, 1U, 1U, 60U);
    seq_state_init_from_scan(&core.snap.seq, scan, 2, NULL, NULL);

    mock_t m = mock_ok();
    m.sht_ok = m.gy_ok = m.sgp_ok = false; /* all channels fail */
    sensor_hub_drivers_t drv = mock_drv(&m);
    sensor_hub_core_tick(&core, &drv, 3000U);
    TEST_ASSERT_EQUAL_UINT16(0U, core.cache.sensor_status_mask);
    TEST_ASSERT_EQUAL_UINT16(INVALID_VOC_VALUE, core.cache.current_voc);

    sensor_record_t rec = {0};
    TEST_ASSERT_TRUE(sensor_hub_core_build_record(&core, 1767225720U, true, &rec));
    TEST_ASSERT_EQUAL_UINT16(43U, rec.seq_id); /* continues after scan max */
    TEST_ASSERT_EQUAL_UINT32(1U, sensor_record_get_epoch(&rec));
    TEST_ASSERT_EQUAL_UINT16(REC_FLAG_RTC_SYNCED, rec.status_flags);
    TEST_ASSERT_EQUAL_INT16(INVALID_TEMP_VALUE, rec.temperature);
    TEST_ASSERT_EQUAL_UINT16(INVALID_VOC_VALUE, rec.peak_voc);
    TEST_ASSERT_TRUE(sensor_record_crc32_valid(&rec));

    m.sht_ok = true; /* one channel recovers, others stay invalid */
    sensor_hub_core_tick(&core, &drv, 3001U);
    TEST_ASSERT_EQUAL_UINT16(SENSOR_STATUS_SHT41_VALID,
                             core.cache.sensor_status_mask);
    TEST_ASSERT_EQUAL_FLOAT(25.0f, m.comp_temp);
}
