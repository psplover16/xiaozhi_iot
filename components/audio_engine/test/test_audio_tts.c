/* G-07 Unity：TTS PSRAM 播放 content-type 分派與 finished 事件。
 * 無 SD 亦可播（本測試不掛載 SD）；硬體實跑待上機。 */
#include <string.h>
#include "unity.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "audio_engine.h"
#include "esp_heap_caps.h"

static SemaphoreHandle_t s_done_sem = NULL;
static volatile audio_tts_finish_t s_last_result;

static void test_tts_finished_cb(audio_tts_finish_t result)
{
    s_last_result = result;
    if (s_done_sem != NULL) xSemaphoreGive(s_done_sem);
}

static void ensure_tts_env(void)
{
    if (s_done_sem == NULL) s_done_sem = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_done_sem);
    TEST_ASSERT_EQUAL(ESP_OK, audio_engine_init(NULL));
    TEST_ASSERT_EQUAL(ESP_OK, audio_engine_start_task());
    audio_engine_register_tts_finished_cb(test_tts_finished_cb);
    (void)xSemaphoreTake(s_done_sem, 0);
}

TEST_CASE("TTS mem rejects unknown/mismatched/oversize type (G-07)",
          "[audio_engine]")
{
    ensure_tts_env();
    static const uint8_t wav_magic[44] = { 'R', 'I', 'F', 'F', 0, 0, 0, 0,
                                           'W', 'A', 'V', 'E' };
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED,
                      audio_engine_play_tts_mem(wav_magic, sizeof(wav_magic),
                                                "audio/ogg"));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED,
                      audio_engine_play_tts_mem(wav_magic, sizeof(wav_magic),
                                                NULL));
    /* 宣告 MP3 但內容為 WAV：不誤播 */
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED,
                      audio_engine_play_tts_mem(wav_magic, sizeof(wav_magic),
                                                "audio/mpeg"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE,
                      audio_engine_play_tts_mem(wav_magic, 256U * 1024U + 1U,
                                                "audio/wav"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      audio_engine_play_tts_mem(NULL, 10U, "audio/wav"));
    /* 同步拒絕不發 finished */
    TEST_ASSERT_EQUAL(pdFALSE, xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(100)));
}

TEST_CASE("TTS mem WAV plays from PSRAM and fires finished (G-07)",
          "[audio_engine]")
{
    ensure_tts_env();
    /* 100ms 16kHz mono 16-bit 靜音 WAV */
    uint8_t *wav = heap_caps_calloc(1, 44 + 3200, MALLOC_CAP_SPIRAM);
    TEST_ASSERT_NOT_NULL(wav);
    memcpy(wav, "RIFF", 4);
    memcpy(wav + 8, "WAVEfmt ", 8);
    wav[16] = 16;              /* fmt chunk size */
    wav[20] = 1;               /* PCM */
    wav[22] = 1;               /* mono */
    wav[24] = 0x80; wav[25] = 0x3E; /* 16000 LE */
    wav[34] = 16;              /* bits */
    memcpy(wav + 36, "data", 4);
    wav[40] = (uint8_t)(3200 & 0xFF);
    wav[41] = (uint8_t)(3200 >> 8);
    TEST_ASSERT_EQUAL(ESP_OK, audio_engine_play_tts_mem(wav, 44 + 3200,
                                                        "audio/wav"));
    heap_caps_free(wav); /* play_tts_mem 已複製，呼叫端可立即釋放 */
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(3000)));
    TEST_ASSERT_EQUAL(AUDIO_TTS_FINISHED_COMPLETED, s_last_result);
}

/* T-03-07：無 SD TTS 播放中 barge-in，<50ms 打斷且 finished=ABORTED */
TEST_CASE("Barge-in during PSRAM TTS aborts within 50ms (T-03-07)",
          "[audio_engine]")
{
    ensure_tts_env();
    /* 2 秒 16kHz mono 靜音 WAV（不掛載 SD 亦可播） */
    size_t data_len = 64000U;
    uint8_t *wav = heap_caps_calloc(1, 44 + data_len, MALLOC_CAP_SPIRAM);
    TEST_ASSERT_NOT_NULL(wav);
    memcpy(wav, "RIFF", 4);
    memcpy(wav + 8, "WAVEfmt ", 8);
    wav[16] = 16;
    wav[20] = 1;
    wav[22] = 1;
    wav[24] = 0x80; wav[25] = 0x3E;
    wav[28] = 0x00; wav[29] = 0x7D; /* byte rate 32000 */
    wav[32] = 2;
    wav[34] = 16;
    memcpy(wav + 36, "data", 4);
    wav[40] = (uint8_t)(data_len & 0xFFU);
    wav[41] = (uint8_t)((data_len >> 8) & 0xFFU);
    wav[42] = (uint8_t)((data_len >> 16) & 0xFFU);
    TEST_ASSERT_EQUAL(ESP_OK, audio_engine_play_tts_mem(
                                  wav, 44 + data_len, "audio/wav"));
    heap_caps_free(wav);
    vTaskDelay(pdMS_TO_TICKS(100)); /* 確認進入播放 */
    int64_t t0 = esp_timer_get_time();
    audio_engine_trigger_barge_in();
    int64_t elapsed_us = esp_timer_get_time() - t0;
    TEST_ASSERT_TRUE(elapsed_us >= 0 && elapsed_us < 50000LL);
    TEST_ASSERT_TRUE(audio_engine_is_barge_in());
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(3000)));
    TEST_ASSERT_EQUAL(AUDIO_TTS_FINISHED_ABORTED, s_last_result);
}
