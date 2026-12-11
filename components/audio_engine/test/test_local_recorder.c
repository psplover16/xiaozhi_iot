/* T-03-07 Phase 3 單元測試（下）：錄音 WAV header、檔名同秒序號、
 * 上限/SD 不足安全停止判定、PSRAM ring 溢位，以及裝置端 start/stop
 * （無 SD 安全拒絕；有 SD 驗證檔案 header 與不覆寫，錄音檔不刪除）。 */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "unity.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "audio_engine.h"
#include "local_recorder.h"
#include "sd_media.h"
#include "../local_recorder_core.h"

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

TEST_CASE("Recorder WAV header fields (T-03-06)", "[audio_engine]")
{
    uint8_t h[LOCAL_REC_WAV_HEADER_LEN];
    local_rec_wav_header(h, 0U); /* 虛擬 header */
    TEST_ASSERT_EQUAL_MEMORY("RIFF", h, 4);
    TEST_ASSERT_EQUAL_UINT32(36U, rd32(h + 4));
    TEST_ASSERT_EQUAL_MEMORY("WAVEfmt ", h + 8, 8);
    TEST_ASSERT_EQUAL_UINT32(16000U, rd32(h + 24));
    TEST_ASSERT_EQUAL_UINT32(32000U, rd32(h + 28)); /* byte rate */
    TEST_ASSERT_EQUAL_MEMORY("data", h + 36, 4);
    TEST_ASSERT_EQUAL_UINT32(0U, rd32(h + 40));

    local_rec_wav_header(h, 19200000U); /* 10 分鐘回寫 */
    TEST_ASSERT_EQUAL_UINT32(36U + 19200000U, rd32(h + 4));
    TEST_ASSERT_EQUAL_UINT32(19200000U, rd32(h + 40));
}

TEST_CASE("Recorder path collision sequence (T-03-06)", "[audio_engine]")
{
    char path[64];
    TEST_ASSERT_TRUE(local_rec_format_path(path, sizeof(path),
                                           2026, 12, 12, 3, 4, 5, 1U));
    TEST_ASSERT_EQUAL_STRING("/sdcard/rec/20261212_030405.wav", path);
    TEST_ASSERT_TRUE(local_rec_format_path(path, sizeof(path),
                                           2026, 12, 12, 3, 4, 5, 2U));
    TEST_ASSERT_EQUAL_STRING("/sdcard/rec/20261212_030405_2.wav", path);
    TEST_ASSERT_FALSE(local_rec_format_path(path, sizeof(path),
                                            2026, 13, 12, 3, 4, 5, 1U));
    TEST_ASSERT_FALSE(local_rec_format_path(path, 10U,
                                            2026, 12, 12, 3, 4, 5, 1U));
}

TEST_CASE("Recorder limit and SD-full stop decision (T-03-06)",
          "[audio_engine]")
{
    TEST_ASSERT_EQUAL_UINT16(1U, local_rec_clamp_minutes(0U));
    TEST_ASSERT_EQUAL_UINT16(120U, local_rec_clamp_minutes(999U));
    TEST_ASSERT_EQUAL_UINT32(19200000U, local_rec_max_data_bytes(10U));
    TEST_ASSERT_EQUAL(LOCAL_REC_STOP_NONE,
                      local_rec_stop_decision(0U, 100U, 10U, false, false));
    TEST_ASSERT_EQUAL(LOCAL_REC_STOP_MAX_DURATION,
                      local_rec_stop_decision(100U, 100U, 10U, false, false));
    TEST_ASSERT_EQUAL(LOCAL_REC_STOP_SD_FULL,
                      local_rec_stop_decision(0U, 100U, 0U, false, false));
    TEST_ASSERT_EQUAL(LOCAL_REC_STOP_SD_FULL,
                      local_rec_stop_decision(0U, 100U, 10U, true, true));
    TEST_ASSERT_EQUAL(LOCAL_REC_STOP_WRITE_ERROR,
                      local_rec_stop_decision(0U, 100U, 10U, true, false));
}

TEST_CASE("Recorder PSRAM ring wrap and overflow (T-03-06)",
          "[audio_engine]")
{
    uint8_t buf[8];
    uint8_t out[8];
    local_rec_ring_t ring;
    local_rec_ring_init(&ring, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT32(6U, local_rec_ring_push(
                                     &ring, (const uint8_t *)"abcdef", 6U));
    TEST_ASSERT_EQUAL_UINT32(4U, local_rec_ring_pop(&ring, out, 4U));
    TEST_ASSERT_EQUAL_MEMORY("abcd", out, 4);
    TEST_ASSERT_EQUAL_UINT32(6U, local_rec_ring_push(
                                     &ring, (const uint8_t *)"ghijkl", 6U));
    TEST_ASSERT_EQUAL_UINT32(8U, ring.count);
    /* 滿載溢位：接受 0，呼叫端據此安全停止而非阻塞音訊 */
    TEST_ASSERT_EQUAL_UINT32(0U, local_rec_ring_push(
                                     &ring, (const uint8_t *)"z", 1U));
    TEST_ASSERT_EQUAL_UINT32(8U, local_rec_ring_pop(&ring, out, 8U));
    TEST_ASSERT_EQUAL_MEMORY("efghijkl", out, 8);
}

TEST_CASE("Recorder start/stop safe finalize (T-03-06)", "[audio_engine]")
{
    TEST_ASSERT_EQUAL(ESP_OK, audio_engine_init(NULL));
    TEST_ASSERT_EQUAL(ESP_OK, audio_engine_start_task());
    (void)sd_media_init();
    if (!sd_media_is_mounted()) {
        /* 無 SD：安全拒絕，不崩潰、不假裝錄音 */
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, local_recorder_start());
        TEST_ASSERT_FALSE(local_recorder_is_running());
        return;
    }
    local_recorder_set_max_minutes(1U);
    TEST_ASSERT_EQUAL(ESP_OK, local_recorder_start());
    TEST_ASSERT_TRUE(local_recorder_is_running());
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, local_recorder_start());
    char path1[64];
    TEST_ASSERT_EQUAL(ESP_OK, local_recorder_get_path(path1, sizeof(path1)));
    vTaskDelay(pdMS_TO_TICKS(300));
    TEST_ASSERT_EQUAL(ESP_OK, local_recorder_stop());
    TEST_ASSERT_FALSE(local_recorder_is_running());
    TEST_ASSERT_EQUAL(LOCAL_REC_STOP_MANUAL,
                      local_recorder_last_stop_reason());

    struct stat st;
    TEST_ASSERT_EQUAL(0, stat(path1, &st));
    TEST_ASSERT_TRUE(st.st_size >= (off_t)LOCAL_REC_WAV_HEADER_LEN);
    FILE *fp = fopen(path1, "rb");
    TEST_ASSERT_NOT_NULL(fp);
    uint8_t h[LOCAL_REC_WAV_HEADER_LEN];
    TEST_ASSERT_EQUAL_UINT32(LOCAL_REC_WAV_HEADER_LEN,
                             (uint32_t)fread(h, 1, sizeof(h), fp));
    fclose(fp);
    /* header data 長度與實際檔案大小一致（安全存檔回寫正確） */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)st.st_size - LOCAL_REC_WAV_HEADER_LEN,
                             rd32(h + 40));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)st.st_size - 8U, rd32(h + 4));

    /* 立即再錄：不得覆寫前一檔（同秒序號或新秒檔名必不同） */
    TEST_ASSERT_EQUAL(ESP_OK, local_recorder_start());
    char path2[64];
    TEST_ASSERT_EQUAL(ESP_OK, local_recorder_get_path(path2, sizeof(path2)));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(path1, path2));
    TEST_ASSERT_EQUAL(ESP_OK, local_recorder_stop());
    TEST_ASSERT_EQUAL(0, stat(path1, &st)); /* 前一錄音仍在，永不刪除 */
    local_recorder_set_max_minutes(10U);     /* 還原預設 */
}
