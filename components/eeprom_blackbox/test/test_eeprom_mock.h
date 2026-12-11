/* Unity 測試共用 mock（每 TU 一份 static 狀態）。硬體實跑前僅編入驗證。 */
#pragma once
#include <string.h>
#include "unity.h"
#include "eeprom_blackbox.h"
#include "system_types.h"
#include "board_config.h"
#include "esp_heap_caps.h"
/* T-06-05 SRAM budget: the 32 KB mock image lives in PSRAM, allocated
 * once per TU on first reset_all(). As static BSS it cost 3 x 32 KB
 * of internal DRAM in the production image (one copy per test TU),
 * leaving <7 KB DRAM headroom. */
static __attribute__((unused)) uint8_t *s_mock;
static __attribute__((unused)) bool s_page_violated, s_shape_bad;
static __attribute__((unused)) uint32_t s_write_count, s_big_reads; /* 512B sequential read 次數 */
static __attribute__((unused)) uint16_t s_last_addr;
static __attribute__((unused)) size_t s_last_len;
static __attribute__((unused)) synced_watermark_t s_wm;
static __attribute__((unused)) bool s_wm_present, s_flush_ok, s_torn_next; /* 下一筆 32B 寫入半截失敗 */
static __attribute__((unused)) size_t s_flushed, s_flush_partial; /* >0: 只落盤前綴並回失敗 */
static __attribute__((unused)) uint32_t s_warn_calls, s_flush_calls;
static __attribute__((unused)) void warn_cb(uint16_t u, bool full, bool legacy)
{ (void)u; (void)full; (void)legacy; s_warn_calls++; }
static __attribute__((unused)) esp_err_t mock_wr(uint16_t a, const uint8_t *d, size_t l)
{
    if ((uint32_t)a + l > EEPROM_TOTAL_BYTES) return ESP_ERR_INVALID_ARG;
    if (l > EEPROM_PAGE_SIZE || (a % EEPROM_PAGE_SIZE) + l > EEPROM_PAGE_SIZE)
        s_page_violated = true;
    if (l == EEPROM_RECORD_SIZE) { /* T-02-01 單筆寫入形狀 */
        s_write_count++;
        s_last_addr = a;
        s_last_len = l;
        if (a % EEPROM_RECORD_SIZE != 0U) s_shape_bad = true;
    } else if (l != EEPROM_PAGE_SIZE) {
        s_shape_bad = true; /* 僅允許 32B 紀錄或 64B 抹除頁 */
    }
    if (s_torn_next && l == EEPROM_RECORD_SIZE) {
        s_torn_next = false;
        memcpy(&s_mock[a], d, 16U); /* 5ms 寫入中途斷電：半截 */
        return ESP_FAIL;
    }
    memcpy(&s_mock[a], d, l);
    return ESP_OK;
}
static __attribute__((unused)) esp_err_t mock_rd(uint16_t a, uint8_t *d, size_t l)
{
    if ((uint32_t)a + l > EEPROM_TOTAL_BYTES) return ESP_ERR_INVALID_ARG;
    if (l == 512U) s_big_reads++;
    memcpy(d, &s_mock[a], l);
    return ESP_OK;
}
static __attribute__((unused)) esp_err_t wm_load(synced_watermark_t *o)
{
    if (!s_wm_present) return ESP_ERR_NOT_FOUND;
    *o = s_wm;
    return ESP_OK;
}
static __attribute__((unused)) esp_err_t wm_save(const synced_watermark_t *w)
{
    s_wm = *w; s_wm_present = true;
    return ESP_OK;
}
static __attribute__((unused)) esp_err_t flush_cb(const sensor_record_t *r, size_t n, size_t *out)
{
    (void)r;
    s_flush_calls++;
    *out = 0U;
    if (s_flush_partial > 0U && s_flush_partial < n) {
        *out = s_flush_partial;
        s_flushed = s_flush_partial;
        return ESP_FAIL; /* G-04 部分成功 */
    }
    if (!s_flush_ok) return ESP_FAIL;
    *out = n;
    s_flushed = n;
    return ESP_OK;
}
static __attribute__((unused)) void reset_all(void)
{
    if (s_mock == NULL) {
        s_mock = heap_caps_malloc(EEPROM_TOTAL_BYTES,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        TEST_ASSERT_NOT_NULL(s_mock);
    }
    memset(s_mock, 0xFF, EEPROM_TOTAL_BYTES);
    s_page_violated = false; s_shape_bad = false; s_write_count = 0; s_big_reads = 0;
    memset(&s_wm, 0, sizeof(s_wm));
    s_wm_present = false; s_flush_ok = false; s_flushed = 0; s_flush_partial = 0;
    s_warn_calls = 0; s_flush_calls = 0; s_torn_next = false;
    eeprom_bb_set_watermark_store(wm_load, wm_save);
    eeprom_bb_register_flush_cb(flush_cb);
    eeprom_bb_register_warn_cb(warn_cb);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    eeprom_bb_set_warn_pct(90U); /* init 後套用，避免舊 ctx 水位誤觸轉存 */
}
static __attribute__((unused)) void push_seq(uint16_t seq)
{
    sensor_record_t rec = {.timestamp = 1700000000U + seq, .seq_id = seq,
                           .temperature = 250, .humidity = 550, .lux = 200,
                           .status_flags = REC_FLAG_SHT41_VALID};
    uint8_t alert = 0;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_push_record(&rec, &alert));
}
