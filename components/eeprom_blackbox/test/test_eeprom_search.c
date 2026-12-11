/* T-02-03/T-02-04 Unity 測試。 */
#include "test_eeprom_mock.h"
TEST_CASE("eeprom T-02-03: head search empty/prefix/wrapped/epoch-wrap",
          "[eeprom_blackbox]")
{
    reset_all();
    uint16_t head = 99U, total = 99U;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_find_write_head(&head, &total));
    TEST_ASSERT_EQUAL_UINT16(0U, head);   /* 全空 */
    TEST_ASSERT_EQUAL_UINT16(0U, total);
    for (uint16_t i = 0; i < 100U; i++) push_seq(i);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_mark_synced(0U, 49U));
    s_big_reads = 0;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd)); /* 重開機 */
    TEST_ASSERT_EQUAL_UINT32(64U, s_big_reads); /* 32KB/512B 有界掃描 */
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_find_write_head(&head, &total));
    TEST_ASSERT_EQUAL_UINT16(100U, head);  /* 前綴端點 */
    TEST_ASSERT_EQUAL_UINT16(100U, total); /* 有效筆數，非未同步 50 */
    TEST_ASSERT_EQUAL_UINT16(50U, eeprom_bb_get_unsynced_count());
    /* 環形回收：slot0 與 slot1023 皆有效、seq 斷層在回收區 */
    reset_all();
    for (uint16_t i = 0; i < 1024U; i++) push_seq(i);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_mark_synced(0U, 99U));
    for (uint16_t i = 1024U; i < 1124U; i++) push_seq(i);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    eeprom_bb_status_t st;
    eeprom_bb_get_status(&st);
    TEST_ASSERT_EQUAL_UINT16(100U, st.write_idx);
    TEST_ASSERT_EQUAL_UINT16(1123U, st.max_seq);
    TEST_ASSERT_TRUE(st.full);
    /* seq 跨 65535：epoch 判定 max，不靠 seq 大小猜測 */
    reset_all();
    sensor_record_t rec = {.timestamp = 1U, .temperature = 250};
    rec.seq_id = 65534U; sensor_record_set_epoch(&rec, 0U);
    uint8_t alert = 0;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_push_record(&rec, &alert));
    rec.seq_id = 65535U;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_push_record(&rec, &alert));
    rec.seq_id = 0U; sensor_record_set_epoch(&rec, 1U);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_push_record(&rec, &alert));
    rec.seq_id = 1U;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_push_record(&rec, &alert));
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    eeprom_bb_get_status(&st);
    TEST_ASSERT_EQUAL_UINT16(4U, st.write_idx);
    TEST_ASSERT_EQUAL_UINT32(1U, st.max_epoch);
    TEST_ASSERT_EQUAL_UINT16(1U, st.max_seq);
}
TEST_CASE("eeprom T-02-04: torn recycle/foreign chip/legacy endpoint",
          "[eeprom_blackbox]")
{
    reset_all(); /* 回收已處理 slot 時半截寫入：標修復、下一筆覆寫 */
    for (uint16_t i = 0; i < 1024U; i++) push_seq(i);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_mark_synced(0U, 99U));
    s_torn_next = true;
    sensor_record_t rec = {.timestamp = 1U, .seq_id = 1024U, .temperature = 250};
    uint8_t alert = 0;
    TEST_ASSERT_EQUAL(ESP_FAIL, eeprom_bb_push_record(&rec, &alert));
    eeprom_bb_status_t st;
    eeprom_bb_get_status(&st);
    TEST_ASSERT_EQUAL_UINT16(1023U, st.valid_count); /* 損壞不計有效 */
    TEST_ASSERT_EQUAL_UINT16(0U, st.write_idx);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_push_record(&rec, &alert));
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    eeprom_bb_get_status(&st);
    TEST_ASSERT_EQUAL_UINT16(1024U, st.valid_count);
    TEST_ASSERT_EQUAL_UINT16(1024U, st.max_seq);
    memset(s_mock, 0x00, EEPROM_TOTAL_BYTES); /* 外來/全損壞晶片：保留警告 */
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    eeprom_bb_get_status(&st);
    TEST_ASSERT_TRUE(st.unrecognized);
    TEST_ASSERT_EQUAL_UINT16(1024U, st.corrupt_count);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, eeprom_bb_push_record(&rec, &alert));
    TEST_ASSERT_EQUAL_UINT8(0x00U, s_mock[0]); /* 未靜默清除 */
    reset_all(); /* 舊佈局資料區端點損壞：可修復、遷移不死結 */
    memset(s_mock, 0xFF, EEPROM_TOTAL_BYTES);
    uint32_t magic = 0x585A5354UL; uint16_t cnt = 2U;
    memcpy(s_mock, &magic, 4U); memcpy(s_mock + 4, &cnt, 2U);
    uint32_t crc = board_calc_crc32(s_mock, 8U);
    memcpy(s_mock + 8, &crc, 4U);
    for (uint16_t i = 0; i < 2U; i++) {
        sensor_record_t r = {.timestamp = 1700000000U + i, .seq_id = i,
                             .temperature = 250, .status_flags = 1U};
        sensor_record_finalize_crc32(&r);
        memcpy(&s_mock[(32U + i) * 32U], &r, 32U);
    }
    memset(&s_mock[34U * 32U], 0xA5, 16U); /* 資料區端點半截損壞 */
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    eeprom_bb_get_status(&st);
    TEST_ASSERT_TRUE(st.legacy_pending);
    TEST_ASSERT_EQUAL_UINT16(34U, st.write_idx); /* 修復定位 */
    TEST_ASSERT_EQUAL_UINT16(0U, st.corrupt_count);
    s_flush_ok = true;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_try_flush()); /* 轉存+完成遷移 */
    eeprom_bb_get_status(&st);
    TEST_ASSERT_FALSE(st.legacy_pending);
}
