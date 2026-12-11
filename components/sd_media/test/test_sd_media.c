/* G-05 Unity 測試：raw 格式契約/檔名/去重純函式 + 條件式實卡 append。
 * 硬體實跑前僅為編入驗證，不得宣稱通過。 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "unity.h"
#include "sd_media.h"
#include "sd_media_logger.h"
#include "system_types.h"

static sensor_record_t make_rec(uint16_t seq)
{
    sensor_record_t r = {.timestamp = 1700000000U + seq, .seq_id = seq,
                         .temperature = 250, .humidity = 550, .lux = 200,
                         .status_flags = REC_FLAG_SHT41_VALID};
    sensor_record_finalize_crc32(&r);
    return r;
}

TEST_CASE("sd_media: format detection & argument validation", "[sd_media]")
{
    TEST_ASSERT_EQUAL(AUDIO_FMT_WAV, sd_media_detect_format("/sdcard/alert.wav"));
    TEST_ASSERT_EQUAL(AUDIO_FMT_WAV, sd_media_detect_format("/sdcard/ALERT.WAV"));
    TEST_ASSERT_EQUAL(AUDIO_FMT_MP3, sd_media_detect_format("/sdcard/music/bgm.mp3"));
    TEST_ASSERT_EQUAL(AUDIO_FMT_UNKNOWN, sd_media_detect_format("/sdcard/notes.txt"));
    TEST_ASSERT_EQUAL(AUDIO_FMT_UNKNOWN, sd_media_detect_format(NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, sd_media_play_audio(NULL));

    sensor_record_t rec = make_rec(1U);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      sd_media_append_records(20261119U, NULL, 1U));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      sd_media_append_records(20261119U, &rec, 0U));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, /* 不合法日期 */
                      sd_media_append_records(20261340U, &rec, 1U));
    rec.crc32 ^= 0xFFU; /* CRC 無效紀錄拒寫 */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      sd_media_append_records(20261119U, &rec, 1U));
    sd_media_stop_audio();
    TEST_ASSERT_FALSE(sd_media_is_playing());
}

TEST_CASE("sd log format: names, dates, tail dedup", "[sd_media][g05]")
{
    uint32_t d = 0, suffix = 0;
    TEST_ASSERT_TRUE(sd_log_name_parse_bin("20261212.bin", &d));
    TEST_ASSERT_EQUAL_UINT32(20261212U, d);
    TEST_ASSERT_FALSE(sd_log_name_parse_bin("20261212.synced", NULL));
    TEST_ASSERT_FALSE(sd_log_name_parse_bin("20260230.bin", NULL)); /* 2/30 */
    TEST_ASSERT_TRUE(sd_log_date_valid(20240229U));
    TEST_ASSERT_FALSE(sd_log_date_valid(20230229U));
    TEST_ASSERT_TRUE(sd_log_name_parse_synced("20261212.synced", &d, &suffix));
    TEST_ASSERT_EQUAL_UINT32(1U, suffix);
    TEST_ASSERT_TRUE(sd_log_name_parse_synced("20261212_3.synced", &d, &suffix));
    TEST_ASSERT_EQUAL_UINT32(3U, suffix);
    TEST_ASSERT_FALSE(sd_log_name_parse_synced("20261212_1.synced", NULL, NULL));
    TEST_ASSERT_FALSE(sd_log_name_parse_synced("20261212.bin", NULL, NULL));

    sensor_record_t tail[3] = {make_rec(1U), make_rec(2U), make_rec(3U)};
    sensor_record_t in1[2] = {make_rec(2U), make_rec(3U)};
    sensor_record_t in2[3] = {make_rec(3U), make_rec(4U), make_rec(5U)};
    sensor_record_t in3[1] = {make_rec(9U)};
    TEST_ASSERT_EQUAL_UINT32(2U, sd_log_tail_dedup_count(tail, 3U, in1, 2U));
    TEST_ASSERT_EQUAL_UINT32(1U, sd_log_tail_dedup_count(tail, 3U, in2, 3U));
    TEST_ASSERT_EQUAL_UINT32(0U, sd_log_tail_dedup_count(tail, 3U, in3, 1U));
}

TEST_CASE("sd_media: degraded guard & conditional raw append/synced", "[sd_media]")
{
    if (!sd_media_is_mounted()) (void)sd_media_init();
    sensor_record_t batch1[3] = {make_rec(10U), make_rec(11U), make_rec(12U)};
    if (!sd_media_is_mounted()) {
        TEST_ASSERT_EQUAL_UINT32(0U, sd_media_get_free_mb());
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                          sd_media_append_records(20261119U, batch1, 3U));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, sd_media_purge_old_archives(100U));
        return;
    }
    const uint32_t date = 20991231U;
    unlink("/sdcard/logs/20991231.bin");
    unlink("/sdcard/logs/20991231.synced");
    unlink("/sdcard/logs/20991231_2.synced");
    TEST_ASSERT_EQUAL(ESP_OK, sd_media_append_records(date, batch1, 3U));
    sensor_record_t batch2[2] = {make_rec(13U), make_rec(14U)};
    TEST_ASSERT_EQUAL(ESP_OK, sd_media_append_records(date, batch2, 2U));
    struct stat st;
    TEST_ASSERT_EQUAL(0, stat("/sdcard/logs/20991231.bin", &st));
    TEST_ASSERT_EQUAL_INT32(5 * 32, (int32_t)st.st_size); /* raw 無 header */
    /* 重試同一批：尾端去重，大小不變 */
    TEST_ASSERT_EQUAL(ESP_OK, sd_media_append_records(date, batch2, 2U));
    TEST_ASSERT_EQUAL(0, stat("/sdcard/logs/20991231.bin", &st));
    TEST_ASSERT_EQUAL_INT32(5 * 32, (int32_t)st.st_size);
    /* 大小核對不符不處置；相符改名 .synced */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      sd_media_handle_sync_complete(date, SD_SYNC_ACTION_KEEP, 32U));
    TEST_ASSERT_EQUAL(ESP_OK, sd_media_handle_sync_complete(
                          date, SD_SYNC_ACTION_KEEP, (uint32_t)st.st_size));
    TEST_ASSERT_EQUAL(0, stat("/sdcard/logs/20991231.synced", &st));
    TEST_ASSERT_EQUAL(ESP_OK, sd_media_purge_old_archives(0U)); /* 不刪任何檔 */
    unlink("/sdcard/logs/20991231.synced");
}
