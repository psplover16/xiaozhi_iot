/* T-06-05 integration/stress Unity cases (compiled into firmware;
 * hardware run pending -- these do NOT replace the 5x power-pull,
 * no-SD dialogue, or 2-hour soak acceptance in ACCEPTANCE_CHECKLIST.md).
 * Pure-logic long runs that are safe on device: seq wrap monotonicity,
 * torn-tail boot rescan over 5 simulated power losses, 5000-record
 * FIFO drain under partial ACK + intermittent failure, heap budget
 * snapshot against the >2 KB SRAM-minimum criterion. */
#include "unity.h"
#include "net_manager.h"
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"

TEST_CASE("T-06-05 seq allocation 200k monotonic across wraps",
          "[phase6]")
{
    seq_state_t st = {0};
    uint32_t prev_epoch = 0;
    uint16_t prev_seq = 0;
    unsigned wraps = 0;
    for (uint32_t i = 0; i < 200000U; i++) {
        uint32_t epoch;
        uint16_t seq;
        TEST_ASSERT_TRUE(seq_state_allocate(&st, &epoch, &seq));
        if (i > 0U) {
            TEST_ASSERT_TRUE(seq_compare(epoch, seq, prev_epoch,
                                         prev_seq) > 0);
            if (seq == 0U) {
                wraps++;
                TEST_ASSERT_EQUAL_UINT32(prev_epoch + 1U, epoch);
                TEST_ASSERT_EQUAL_UINT16(0xFFFFU, prev_seq);
            }
        }
        prev_epoch = epoch;
        prev_seq = seq;
    }
    TEST_ASSERT_EQUAL_UINT(3U, wraps); /* 65536*3 < 200000 < 65536*4 */
    TEST_ASSERT_EQUAL_UINT32(3U, prev_epoch);
}

/* Simulated EEPROM image in PSRAM (1024 slots x 32 B). Each cycle
 * appends records, tears the last write (CRC corrupt, as a power cut
 * mid-page-write would), then rescans: continuation must never reuse
 * a surviving (epoch, seq) and must skip the torn record. */
TEST_CASE("T-06-05 torn-tail boot rescan x5 power-loss cycles",
          "[phase6]")
{
    sensor_record_t *img = heap_caps_malloc(
        EEPROM_MAX_RECORDS * sizeof(sensor_record_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_NULL(img);
    memset(img, 0xFF, EEPROM_MAX_RECORDS * sizeof(sensor_record_t));
    seq_state_t st = {0};
    size_t slot = 0;
    for (int cycle = 0; cycle < 5; cycle++) {
        for (int i = 0; i < 37; i++) {
            uint32_t epoch;
            uint16_t seq;
            TEST_ASSERT_TRUE(seq_state_allocate(&st, &epoch, &seq));
            sensor_record_t *r = &img[slot++];
            memset(r, 0, sizeof(*r));
            r->timestamp = 1700000000U + (uint32_t)slot * 60U;
            r->seq_id = seq;
            r->temperature = 250;
            sensor_record_set_epoch(r, epoch);
            sensor_record_finalize_crc32(r);
        }
        /* Power cut during the next page write: torn tail record. */
        sensor_record_t *torn = &img[slot];
        memset(torn, 0, sizeof(*torn));
        torn->timestamp = 1700000000U + (uint32_t)slot * 60U;
        torn->seq_id = st.next_seq;
        sensor_record_set_epoch(torn, st.seq_epoch);
        sensor_record_finalize_crc32(torn);
        torn->temperature ^= 0x5A5A; /* payload changed, CRC stale */
        TEST_ASSERT_FALSE(sensor_record_crc32_valid(torn));

        seq_state_t rebooted = {0};
        size_t skipped = 0;
        seq_state_init_from_scan(&rebooted, img, EEPROM_MAX_RECORDS,
                                 NULL, &skipped);
        TEST_ASSERT_TRUE(skipped >= 1U);
        /* Continuation equals the torn record's seq (it never landed)
         * and is strictly after every surviving record. */
        TEST_ASSERT_EQUAL_UINT32(st.seq_epoch, rebooted.seq_epoch);
        TEST_ASSERT_EQUAL_UINT16(st.next_seq, rebooted.next_seq);
        st = rebooted;
        memset(torn, 0xFF, sizeof(*torn)); /* slot reused next cycle */
    }
    heap_caps_free(img);
}

/* 5000-record drain: peek synthesises FIFO records, upload accepts a
 * deterministic partial prefix and fails every 17th call (ACK loss).
 * Order, batch cap, retention and eventual live-unlock are checked. */
#define STRESS_TOTAL 5000U
static size_t s_head;        /* next unACKed index */
static size_t s_expect;      /* next index upload must present */
static unsigned s_calls;
static esp_err_t stress_peek(sensor_record_t *o, size_t m, size_t *n,
                             void *c)
{
    (void)c;
    size_t rem = s_head < STRESS_TOTAL ? STRESS_TOTAL - s_head : 0U;
    size_t k = rem < m ? rem : m;
    for (size_t i = 0; i < k; i++) {
        memset(&o[i], 0, sizeof(o[i]));
        o[i].timestamp = 1700000000U + (uint32_t)(s_head + i) * 60U;
        o[i].seq_id = (uint16_t)((s_head + i) & 0xFFFFU);
        sensor_record_set_epoch(&o[i], (uint32_t)((s_head + i) >> 16));
        sensor_record_finalize_crc32(&o[i]);
    }
    *n = k;
    return ESP_OK;
}
static esp_err_t stress_ack(size_t n, void *c)
{
    (void)c;
    s_head += n;
    return ESP_OK;
}
static esp_err_t stress_upload(const sensor_record_t *b, size_t n,
                               size_t *acc)
{
    TEST_ASSERT_TRUE(n >= 1U && n <= SYNC_BATCH_MAX_RECORDS);
    for (size_t i = 0; i < n; i++) {
        TEST_ASSERT_EQUAL_UINT16((uint16_t)(s_expect & 0xFFFFU),
                                 b[i].seq_id); /* strict FIFO */
        TEST_ASSERT_TRUE(sensor_record_crc32_valid(&b[i]));
        if (i + 1U < n) s_expect++;
    }
    s_calls++;
    if (s_calls % 17U == 0U) { /* ACK lost: retain everything */
        *acc = 0;
        return ESP_FAIL;
    }
    *acc = n / 2U + 1U; /* partial ACK prefix */
    s_expect = s_head + *acc;
    return ESP_OK;
}
TEST_CASE("T-06-05 drain 5000 FIFO partial-ACK intermittent failure",
          "[phase6]")
{
    s_head = 0;
    s_expect = 0;
    s_calls = 0;
    sync_engine_clear_sources();
    const sync_source_t src = {"stress", stress_peek, stress_ack, NULL};
    TEST_ASSERT_EQUAL_INT(ESP_OK, sync_engine_register_source(&src));
    sync_engine_lock_live();
    unsigned retries = 0;
    while (sync_engine_execute(stress_upload) != ESP_OK) {
        TEST_ASSERT_FALSE(sync_engine_is_live_unlocked());
        TEST_ASSERT_TRUE(++retries < 100U); /* must converge */
        s_expect = s_head; /* re-present from retained head */
    }
    TEST_ASSERT_EQUAL_UINT(STRESS_TOTAL, (unsigned)s_head);
    TEST_ASSERT_TRUE(sync_engine_is_live_unlocked());
    TEST_ASSERT_EQUAL_INT(SYNC_STAGE_LIVE, sync_pipeline_stage());
    sync_engine_clear_sources();
}

/* Heap snapshot vs the T-06-05 criterion (SRAM minimum > 2 KB).
 * This checks the boot/Unity-time floor only; the 2-hour soak value
 * must still be read from the "Boot memory" log after the soak. */
TEST_CASE("T-06-05 heap budget snapshot SRAM min over 2KB",
          "[phase6]")
{
    size_t sram_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                                               MALLOC_CAP_8BIT);
    size_t sram_min = heap_caps_get_minimum_free_size(
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM |
                                                MALLOC_CAP_8BIT);
    size_t psram_min = heap_caps_get_minimum_free_size(
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    printf("T-06-05 heap: SRAM free=%u min=%u, PSRAM free=%u min=%u\n",
           (unsigned)sram_free, (unsigned)sram_min,
           (unsigned)psram_free, (unsigned)psram_min);
    TEST_ASSERT_TRUE(sram_min > 2048U);
    TEST_ASSERT_TRUE(psram_free > 0U);
}
