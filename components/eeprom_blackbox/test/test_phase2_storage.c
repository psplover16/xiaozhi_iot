/* T-02-07 Phase 2 儲存整合單元測試（驗收對照 tasks.md）：
 * 1. 寫入 100 筆，開機搜尋回傳正確筆數/寫入端點。
 * 2. 整批導出跨日分組（UTC+8 日期純函式）、.synced 同日序號判定。
 * 3. 部分成功回復、synced watermark、不覆寫未同步（新決策：
 *    90% 警告/寫滿停止，舊 80%/overflow flush 預期已廢棄）。
 * SD 實卡 append/雙模處置見 sd_media test（T-02-05/T-02-06 案例）；
 * 硬體實跑前僅為編入驗證，不得宣稱通過。 */
#include "test_eeprom_mock.h"
#include "sd_media_logger.h"

TEST_CASE("phase2 T-02-07: write 100, boot search count/head",
          "[eeprom_blackbox][phase2]")
{
    reset_all();
    for (uint16_t i = 0; i < 100U; i++) push_seq(i);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd)); /* 重開機 */
    uint16_t head = 0, total = 0;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_find_write_head(&head, &total));
    TEST_ASSERT_EQUAL_UINT16(100U, total);
    TEST_ASSERT_EQUAL_UINT16(100U, head);
    TEST_ASSERT_EQUAL_UINT16(100U, eeprom_bb_get_unsynced_count());
    sensor_record_t out[100];
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_read_records(0U, out, 100U));
    TEST_ASSERT_EQUAL_UINT16(0U, out[0].seq_id);
    TEST_ASSERT_EQUAL_UINT16(99U, out[99].seq_id);
    for (uint16_t i = 0; i < 100U; i++)
        TEST_ASSERT_TRUE(sensor_record_crc32_valid(&out[i]));
}

TEST_CASE("phase2 T-02-07: cross-day grouping dates, synced suffix order",
          "[eeprom_blackbox][phase2]")
{
    /* UTC+8 日界：2026-12-11 15:59:59Z = 23:59:59+8；+1 秒跨日 */
    TEST_ASSERT_EQUAL_UINT32(20261211U, sd_log_date_utc8_from_unix(1797004799U));
    TEST_ASSERT_EQUAL_UINT32(20261212U, sd_log_date_utc8_from_unix(1797004800U));
    TEST_ASSERT_EQUAL_UINT32(20240229U, sd_log_date_utc8_from_unix(1709136000U));
    TEST_ASSERT_EQUAL_UINT32(20240101U, sd_log_date_utc8_from_unix(1704038400U));
    TEST_ASSERT_EQUAL_UINT32(19700101U, sd_log_date_utc8_from_unix(0U));
    /* 連續同日分組（與 app_storage_flush 相同分組規則）：2+3 跨日 */
    const uint32_t ts[5] = {1797004797U, 1797004799U, 1797004800U,
                            1797004801U, 1797008400U};
    uint32_t dates[5];
    for (size_t i = 0; i < 5U; i++) dates[i] = sd_log_date_utc8_from_unix(ts[i]);
    TEST_ASSERT_EQUAL_UINT32(dates[0], dates[1]);
    TEST_ASSERT_TRUE(dates[1] != dates[2]);
    TEST_ASSERT_EQUAL_UINT32(dates[2], dates[3]);
    TEST_ASSERT_EQUAL_UINT32(dates[3], dates[4]);
    TEST_ASSERT_TRUE(sd_log_date_valid(dates[0]));
    TEST_ASSERT_TRUE(sd_log_date_valid(dates[2]));
    /* .synced 同日序號：無序號=1（最舊）、_2、_3 遞增，purge 依此排序 */
    uint32_t d = 0, suffix = 0;
    TEST_ASSERT_TRUE(sd_log_name_parse_synced("20261212.synced", &d, &suffix));
    TEST_ASSERT_EQUAL_UINT32(1U, suffix);
    TEST_ASSERT_TRUE(sd_log_name_parse_synced("20261212_2.synced", &d, &suffix));
    TEST_ASSERT_EQUAL_UINT32(2U, suffix);
    TEST_ASSERT_TRUE(sd_log_name_parse_synced("20261212_3.synced", &d, &suffix));
    TEST_ASSERT_EQUAL_UINT32(3U, suffix);
    TEST_ASSERT_FALSE(sd_log_name_parse_synced("20261212_1.synced", NULL, NULL));
    TEST_ASSERT_FALSE(sd_log_name_parse_synced("20261212.bin", NULL, NULL));
}

TEST_CASE("phase2 T-02-07: partial flush recovery + watermark survive reboot",
          "[eeprom_blackbox][phase2]")
{
    reset_all();
    for (uint16_t i = 0; i < 5U; i++) push_seq(i);
    s_flush_partial = 2U; /* 第一組落盤、第二組失敗 */
    TEST_ASSERT_EQUAL(ESP_FAIL, eeprom_bb_try_flush());
    TEST_ASSERT_EQUAL_UINT16(3U, eeprom_bb_get_unsynced_count());
    TEST_ASSERT_TRUE(s_wm.flushed_valid);
    TEST_ASSERT_EQUAL_UINT16(1U, s_wm.last_flushed_seq);
    /* 重開機：watermark 持久化還原，已落盤前綴不重送、後段不遺失 */
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    TEST_ASSERT_EQUAL_UINT16(3U, eeprom_bb_get_unsynced_count());
    sensor_record_t out;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_read_records(0U, &out, 1U));
    TEST_ASSERT_EQUAL_UINT16(2U, out.seq_id);
    s_flush_partial = 0U;
    s_flush_ok = true;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_try_flush());
    TEST_ASSERT_EQUAL_UINT32(3U, s_flushed); /* 只送剩餘 3 筆 */
    TEST_ASSERT_EQUAL_UINT16(0U, eeprom_bb_get_unsynced_count());
    TEST_ASSERT_EQUAL_UINT16(4U, s_wm.last_flushed_seq);
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_init(mock_wr, mock_rd));
    TEST_ASSERT_EQUAL_UINT16(0U, eeprom_bb_get_unsynced_count());
}

TEST_CASE("phase2 T-02-07: full never overwrites unsynced (90%/stop policy)",
          "[eeprom_blackbox][phase2]")
{
    reset_all();
    for (uint16_t i = 0; i < 920U; i++) push_seq(i);
    TEST_ASSERT_FALSE(eeprom_bb_is_warn_threshold_reached()); /* 920 不誤報 */
    push_seq(920U); /* 第 921 筆 = 90% 精確警告（非舊 80%） */
    TEST_ASSERT_TRUE(eeprom_bb_is_warn_threshold_reached());
    for (uint16_t i = 921U; i < 1024U; i++) push_seq(i);
    uint8_t before[32];
    memcpy(before, &s_mock[0], 32U);
    sensor_record_t rec = {.timestamp = 1700001024U, .seq_id = 1024U,
                           .temperature = 250,
                           .status_flags = REC_FLAG_SHT41_VALID};
    uint8_t alert = 0;
    /* 寫滿且轉存失敗：停止接受、持續警告，禁止環形覆寫未同步 */
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, eeprom_bb_push_record(&rec, &alert));
    TEST_ASSERT_TRUE((alert & STORAGE_ALERT_EEPROM_FULL) != 0U);
    TEST_ASSERT_EQUAL_MEMORY(before, &s_mock[0], 32U);
    TEST_ASSERT_EQUAL_UINT16(1024U, eeprom_bb_get_unsynced_count());
    /* 雲端 ACK 前綴後才可回收 slot，未 ACK 部分仍完整 */
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_mark_synced(0U, 99U));
    TEST_ASSERT_TRUE(s_wm.synced_valid);
    TEST_ASSERT_EQUAL_UINT16(99U, s_wm.last_synced_seq);
    push_seq(1024U);
    sensor_record_t out;
    TEST_ASSERT_EQUAL(ESP_OK, eeprom_bb_read_records(0U, &out, 1U));
    TEST_ASSERT_EQUAL_UINT16(100U, out.seq_id);
}
