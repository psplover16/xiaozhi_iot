/* G-03/T-02-01~04 Unity 測試（mock EEPROM + mock watermark store）。
 * 硬體實跑前僅為編入驗證，不得宣稱通過。 */
#include <string.h>
#include "unity.h"
#include "eeprom_blackbox.h"
#include "system_types.h"

static uint8_t s_mock[EEPROM_TOTAL_BYTES];
static bool s_page_violated, s_shape_bad;
static uint32_t s_write_count;
static uint16_t s_last_addr;
static size_t s_last_len;
static synced_watermark_t s_wm;
static bool s_wm_present, s_flush_ok;
static size_t s_flushed, s_flush_partial; /* >0: 只落盤前綴並回失敗 */
static uint32_t s_warn_calls, s_flush_calls;
static void warn_cb(uint16_t u, bool full, bool legacy)
{ (void)u; (void)full; (void)legacy; s_warn_calls++; }

static esp_err_t mock_wr(uint16_t a, const uint8_t *d, size_t l)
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
    memcpy(&s_mock[a], d, l);
    return ESP_OK;
}
static esp_err_t mock_rd(uint16_t a, uint8_t *d, size_t l)
{
    if ((uint32_t)a + l > EEPROM_TOTAL_BYTES) return ESP_ERR_INVALID_ARG;
    memcpy(d, &s_mock[a], l);
    return ESP_OK;
}
static esp_err_t wm_load(synced_watermark_t *o)
{
    if (!s_wm_present) return ESP_ERR_NOT_FOUND;
    *o = s_wm;
    return ESP_OK;
}
static esp_err_t wm_save(const synced_watermark_t *w)
{
    s_wm = *w; s_wm_present = true;
    return ESP_OK;
}
static esp_err_t flush_cb(const sensor_record_t *r, size_t n, size_t *out)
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
static void reset_all(void)
{
    memset(s_mock, 0xFF, sizeof(s_mock));
    s_page_violated = false; s_shape_bad = false; s_write_count = 0;
    memset(&s_wm, 0, sizeof(s_wm));
    s_wm_present = false; s_flush_ok = false; s_flushed = 0; s_flush_partial = 0;
    s_warn_calls = 0; s_flush_calls = 0;
    eeprom_bb_set_watermark_store(wm_load, wm_save);
    eeprom_bb_register_flush_cb(flush_cb);
    eeprom_bb_register_warn_cb(warn_cb);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    eeprom_bb_set_warn_pct(90U); /* init 後套用，避免舊 ctx 水位誤觸轉存 */
}
static void push_seq(uint16_t seq)
{
    sensor_record_t rec = {.timestamp = 1700000000U + seq, .seq_id = seq,
                           .temperature = 250, .humidity = 550, .lux = 200,
                           .status_flags = REC_FLAG_SHT41_VALID};
    uint8_t alert = 0;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_push_record(&rec, &alert));
}

TEST_CASE("eeprom G-03: 1024 layout, boot scan, config retired", "[eeprom_blackbox]")
{
    reset_all();
    TEST_ASSERT_EQUAL_UINT32(1024U, EEPROM_MAX_RECORDS);
    sys_config_t cfg;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, eeprom_bb_load_config(&cfg));
    for (uint16_t i = 0; i < 10U; i++) push_seq(i);
    TEST_ASSERT_FALSE(s_page_violated);
    TEST_ASSERT_EQUAL_UINT16(10U, eeprom_bb_get_unsynced_count());
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd)); /* 重開機掃描 */
    eeprom_bb_status_t st;
    eeprom_bb_get_status(&st);
    TEST_ASSERT_EQUAL_UINT16(10U, st.unsynced_count);
    TEST_ASSERT_EQUAL_UINT16(10U, st.write_idx);
    TEST_ASSERT_TRUE(st.has_max_seq);
    TEST_ASSERT_EQUAL_UINT16(9U, st.max_seq);
    sensor_record_t out[10];
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_read_records(0U, out, 10U));
    TEST_ASSERT_EQUAL_UINT16(0U, out[0].seq_id);
    TEST_ASSERT_EQUAL_UINT16(9U, out[9].seq_id);
}

TEST_CASE("eeprom G-03: 921 warn, 1024 no-overwrite, watermark recycle", "[eeprom_blackbox]")
{
    reset_all();
    for (uint16_t i = 0; i < 920U; i++) push_seq(i);
    TEST_ASSERT_FALSE(eeprom_bb_is_warn_threshold_reached());
    sensor_record_t rec = {.timestamp = 1U, .seq_id = 920U, .temperature = 250};
    uint8_t alert = 0;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_push_record(&rec, &alert)); /* 第 921 筆 */
    TEST_ASSERT_TRUE((alert & STORAGE_ALERT_EEPROM_WARN) != 0U);
    for (uint16_t i = 921U; i < 1024U; i++) push_seq(i);
    uint8_t before[32];
    memcpy(before, &s_mock[0], 32U);
    rec.seq_id = 1024U;
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, eeprom_bb_push_record(&rec, &alert));
    TEST_ASSERT_TRUE((alert & STORAGE_ALERT_EEPROM_FULL) != 0U);
    TEST_ASSERT_EQUAL_MEMORY(before, &s_mock[0], 32U); /* 未覆寫未同步 */
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_mark_synced(0U, 99U));
    push_seq(1024U); /* 回收已處理 slot */
    sensor_record_t out;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_read_records(0U, &out, 1U));
    TEST_ASSERT_EQUAL_UINT16(100U, out.seq_id);
    TEST_ASSERT_FALSE(s_page_violated);
}

TEST_CASE("eeprom G-03: corrupt repair/skip, flush watermark, legacy", "[eeprom_blackbox]")
{
    reset_all();
    for (uint16_t i = 0; i < 5U; i++) push_seq(i);
    memset(&s_mock[5U * 32U], 0xA5, 16U); /* 端點半截損壞 */
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    eeprom_bb_status_t st;
    eeprom_bb_get_status(&st);
    TEST_ASSERT_EQUAL_UINT16(5U, st.write_idx); /* 修復定位 */
    push_seq(5U);
    s_mock[2U * 32U] ^= 0xFFU; /* 中段損壞：跳過保留 */
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    eeprom_bb_get_status(&st);
    TEST_ASSERT_EQUAL_UINT16(1U, st.corrupt_count);
    TEST_ASSERT_EQUAL_UINT16(5U, st.unsynced_count);
    s_flush_ok = true;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_try_flush());
    TEST_ASSERT_EQUAL_UINT32(5U, s_flushed);
    TEST_ASSERT_EQUAL_UINT16(0U, eeprom_bb_get_unsynced_count());
    TEST_ASSERT_TRUE(s_wm.flushed_valid);
}

TEST_CASE("eeprom G-04: partial flush advances watermark prefix only",
          "[eeprom_blackbox]")
{
    reset_all();
    for (uint16_t i = 0; i < 5U; i++) push_seq(i);
    s_flush_partial = 2U; /* 第一組落盤、第二組失敗 */
    TEST_ASSERT_EQUAL(ESP_FAIL, eeprom_bb_try_flush());
    TEST_ASSERT_EQUAL_UINT16(3U, eeprom_bb_get_unsynced_count());
    TEST_ASSERT_TRUE(s_wm.flushed_valid);
    TEST_ASSERT_EQUAL_UINT16(1U, s_wm.last_flushed_seq);
    sensor_record_t out;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_read_records(0U, &out, 1U));
    TEST_ASSERT_EQUAL_UINT16(2U, out.seq_id); /* 重試只送剩餘 */
    s_flush_partial = 0U;
    s_flush_ok = true;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_try_flush());
    TEST_ASSERT_EQUAL_UINT32(3U, s_flushed);
    TEST_ASSERT_EQUAL_UINT16(0U, eeprom_bb_get_unsynced_count());
    TEST_ASSERT_EQUAL_UINT16(4U, s_wm.last_flushed_seq);
}

TEST_CASE("eeprom T-02-01: 32KB span, single 32B page writes, API aliases",
          "[eeprom_blackbox]")
{
    reset_all();
    push_seq(0U);
    TEST_ASSERT_EQUAL_UINT32(1U, s_write_count); /* 一筆一次寫入交易 */
    TEST_ASSERT_EQUAL_UINT16(0U, s_last_addr);   /* 起始 0x0000 */
    TEST_ASSERT_EQUAL_UINT32(32U, (uint32_t)s_last_len);
    push_seq(1U);
    TEST_ASSERT_EQUAL_UINT16(32U, s_last_addr);  /* 同頁第二筆 */
    for (uint16_t i = 2U; i < 1024U; i++) push_seq(i);
    TEST_ASSERT_EQUAL_UINT32(1024U, s_write_count);
    TEST_ASSERT_EQUAL_UINT16(32736U, s_last_addr); /* slot 1023 = 32KB 尾 */
    TEST_ASSERT_FALSE(s_page_violated);
    TEST_ASSERT_FALSE(s_shape_bad);
    TEST_ASSERT_EQUAL_UINT16(1024U, eeprom_bb_get_count());
    eeprom_bb_reset_pointer(); /* 重掃推導，不抹除未同步 */
    TEST_ASSERT_EQUAL_UINT16(1024U, eeprom_bb_get_unsynced_count());
    uint16_t head = 0, total = 0;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_find_write_head(&head, &total));
    TEST_ASSERT_EQUAL_UINT16(1024U, total);
}

TEST_CASE("eeprom T-02-02: warn latch, pct re-eval, processed not counted",
          "[eeprom_blackbox]")
{
    reset_all();
    for (uint16_t i = 0; i < 920U; i++) push_seq(i);
    TEST_ASSERT_EQUAL_UINT32(0U, s_warn_calls); /* 920 未達 921 不誤報 */
    push_seq(920U); /* 第 921 筆精確觸發：警告+轉存嘗試各一次 */
    TEST_ASSERT_TRUE(eeprom_bb_is_warn_threshold_reached());
    TEST_ASSERT_EQUAL_UINT32(1U, s_warn_calls);
    TEST_ASSERT_EQUAL_UINT32(1U, s_flush_calls);
    push_seq(921U); /* latch：不重複警告/轉存（轉存失敗不 hammer SD） */
    TEST_ASSERT_EQUAL_UINT32(1U, s_warn_calls);
    TEST_ASSERT_EQUAL_UINT32(1U, s_flush_calls);
    eeprom_bb_set_warn_pct(95U); /* 門檻 972 > 水位 922：解除 latch */
    TEST_ASSERT_FALSE(eeprom_bb_is_warn_threshold_reached());
    eeprom_bb_set_warn_pct(90U); /* 門檻降回 921：立即警告+轉存 */
    TEST_ASSERT_EQUAL_UINT32(2U, s_warn_calls);
    TEST_ASSERT_EQUAL_UINT32(2U, s_flush_calls);
    eeprom_bb_set_warn_pct(10U); /* 無效值保留原門檻 */
    eeprom_bb_status_t st;
    eeprom_bb_get_status(&st);
    TEST_ASSERT_EQUAL_UINT16(921U, st.warn_threshold);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_mark_synced(0U, 199U));
    TEST_ASSERT_EQUAL_UINT16(722U, eeprom_bb_get_unsynced_count());
    TEST_ASSERT_FALSE(eeprom_bb_is_warn_threshold_reached());
    /* valid 仍 922 筆但已處理可回收，水位只計未同步 */
    eeprom_bb_get_status(&st);
    TEST_ASSERT_EQUAL_UINT16(922U, st.valid_count);
}
