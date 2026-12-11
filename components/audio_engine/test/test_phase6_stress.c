/* T-06-05 queue/ring overflow long-run Unity case (compiled in;
 * hardware run pending). Pre-roll ring is pushed far past capacity
 * for a simulated 2-hour 16 kHz stream in chunks; the ring must keep
 * exactly the newest 500 ms, in order, with count never exceeding
 * capacity. Pure logic (audio_preroll_core.h), PSRAM buffer. */
#include "unity.h"
#include "../audio_preroll_core.h"
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"

TEST_CASE("T-06-05 preroll ring overflow 2h stream keeps newest 500ms",
          "[phase6]")
{
    const size_t cap = audio_preroll_samples_for_ms(500U); /* 8000 */
    int16_t *buf = heap_caps_malloc(cap * sizeof(int16_t),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int16_t *chunk = heap_caps_malloc(1600U * sizeof(int16_t),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int16_t *out = heap_caps_malloc(cap * sizeof(int16_t),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_NULL(buf);
    TEST_ASSERT_NOT_NULL(chunk);
    TEST_ASSERT_NOT_NULL(out);
    audio_preroll_core_t core;
    audio_preroll_core_init(&core, buf, cap);

    /* 2 h at 16 kHz = 115.2M samples; push in 100 ms chunks with a
     * value pattern encoding the global sample index mod 30000. */
    const uint64_t total = 2ULL * 3600ULL * 16000ULL;
    uint64_t pushed = 0;
    while (pushed < total) {
        for (size_t i = 0; i < 1600U; i++) {
            chunk[i] = (int16_t)((pushed + i) % 30000ULL);
        }
        audio_preroll_core_push(&core, chunk, 1600U);
        pushed += 1600U;
        TEST_ASSERT_TRUE(core.count <= cap);
    }
    TEST_ASSERT_EQUAL_UINT((unsigned)cap, (unsigned)core.count);
    size_t n = audio_preroll_core_extract(&core, out, cap);
    TEST_ASSERT_EQUAL_UINT((unsigned)cap, (unsigned)n);
    for (size_t i = 0; i < n; i++) {
        uint64_t idx = total - cap + i;
        TEST_ASSERT_EQUAL_INT16((int16_t)(idx % 30000ULL), out[i]);
    }
    TEST_ASSERT_EQUAL_UINT(0U, (unsigned)core.count); /* drained */

    /* Oversized single push keeps only its newest cap samples. */
    for (size_t i = 0; i < 1600U; i++) chunk[i] = (int16_t)i;
    for (int r = 0; r < 10; r++) {
        audio_preroll_core_push(&core, chunk, 1600U);
    }
    TEST_ASSERT_EQUAL_UINT((unsigned)cap, (unsigned)core.count);
    n = audio_preroll_core_extract(&core, out, cap);
    TEST_ASSERT_EQUAL_UINT((unsigned)cap, (unsigned)n);
    TEST_ASSERT_EQUAL_INT16(0, out[0]); /* chunk boundary aligned */
    heap_caps_free(buf);
    heap_caps_free(chunk);
    heap_caps_free(out);
}
