/* T-03-07 Phase 3 單元測試（上）：5 秒 listening window 狀態機、
 * preroll 精確覆寫/提取、barge-in 時間預算。純邏輯 core 直接測，
 * 裝置端 API 驗證狀態串接；硬體實跑待上機。 */
#include <string.h>
#include "unity.h"
#include "audio_engine.h"
#include "voice_chat.h"
#include "../voice_chat_core.h"
#include "../audio_preroll_core.h"
#include "../audio_barge_core.h"

TEST_CASE("5s listening window countdown and timeout (T-03-05)",
          "[audio_engine]")
{
    voice_chat_core_t core;
    voice_chat_core_init(&core);
    TEST_ASSERT_EQUAL(CHAT_STATE_IDLE, core.state);
    TEST_ASSERT_EQUAL_UINT32(100U, voice_chat_core_vad_scale_pct(&core));
    TEST_ASSERT_FALSE(voice_chat_core_tick(&core, 100U)); /* IDLE no-op */
    TEST_ASSERT_FALSE(voice_chat_core_on_speech_start(&core));

    voice_chat_core_on_tts_finished(&core);
    TEST_ASSERT_EQUAL(CHAT_STATE_LISTENING_WINDOW, core.state);
    TEST_ASSERT_EQUAL_UINT32(5000U, core.remaining_ms);
    /* 窗內 VAD 閾值 +20% */
    TEST_ASSERT_EQUAL_UINT32(120U, voice_chat_core_vad_scale_pct(&core));
    for (int i = 0; i < 49; i++)
        TEST_ASSERT_FALSE(voice_chat_core_tick(&core, 100U));
    TEST_ASSERT_EQUAL_UINT32(100U, core.remaining_ms);
    TEST_ASSERT_TRUE(voice_chat_core_tick(&core, 100U)); /* 恰 5 秒逾時 */
    TEST_ASSERT_EQUAL(CHAT_STATE_IDLE, core.state);
    TEST_ASSERT_EQUAL_UINT32(100U, voice_chat_core_vad_scale_pct(&core));
}

TEST_CASE("Listening window speech consume and re-arm (T-03-05)",
          "[audio_engine]")
{
    voice_chat_core_t core;
    voice_chat_core_init(&core);
    voice_chat_core_on_tts_finished(&core);
    TEST_ASSERT_FALSE(voice_chat_core_tick(&core, 2000U));
    /* 窗內語音：消費視窗直接辨識，閾值恢復 */
    TEST_ASSERT_TRUE(voice_chat_core_on_speech_start(&core));
    TEST_ASSERT_EQUAL(CHAT_STATE_IDLE, core.state);
    TEST_ASSERT_EQUAL_UINT32(0U, core.remaining_ms);

    /* 再次播畢重新計時不累加；取消不觸發逾時 */
    voice_chat_core_on_tts_finished(&core);
    TEST_ASSERT_FALSE(voice_chat_core_tick(&core, 4000U));
    voice_chat_core_on_tts_finished(&core);
    TEST_ASSERT_EQUAL_UINT32(5000U, core.remaining_ms);
    voice_chat_core_cancel(&core);
    TEST_ASSERT_EQUAL(CHAT_STATE_IDLE, core.state);
    TEST_ASSERT_FALSE(voice_chat_core_tick(&core, 100U));
}

TEST_CASE("Voice chat device API state wiring (T-03-05)", "[audio_engine]")
{
    TEST_ASSERT_EQUAL(ESP_OK, audio_engine_init(NULL));
    voice_chat_cancel();
    TEST_ASSERT_EQUAL(CHAT_STATE_IDLE, voice_chat_get_state());
    voice_chat_on_tts_finished();
    TEST_ASSERT_EQUAL(CHAT_STATE_LISTENING_WINDOW, voice_chat_get_state());
    uint32_t remaining = voice_chat_remaining_ms();
    TEST_ASSERT_TRUE(remaining <= 5000U && remaining > 4000U);
    voice_chat_tick_100ms();
    TEST_ASSERT_TRUE(voice_chat_remaining_ms() < remaining);
    voice_chat_cancel();
    TEST_ASSERT_EQUAL(CHAT_STATE_IDLE, voice_chat_get_state());
    TEST_ASSERT_EQUAL_UINT32(0U, voice_chat_remaining_ms());
}

TEST_CASE("Preroll 500ms exact overwrite and extract (T-03-07)",
          "[audio_engine]")
{
    TEST_ASSERT_EQUAL_UINT32(8000U, audio_preroll_samples_for_ms(500U));
    static int16_t buf[8];
    static int16_t out[8];
    audio_preroll_core_t core;
    audio_preroll_core_init(&core, buf, 8U);
    int16_t in[12];
    for (int i = 0; i < 12; i++) in[i] = (int16_t)(i + 1);
    audio_preroll_core_push(&core, in, 12U); /* 超容量只留最新 8 筆 */
    TEST_ASSERT_EQUAL_UINT32(8U, core.count);
    TEST_ASSERT_EQUAL_UINT32(8U, audio_preroll_core_extract(&core, out, 8U));
    for (int i = 0; i < 8; i++)
        TEST_ASSERT_EQUAL_INT16((int16_t)(i + 5), out[i]); /* 時間序 */
    TEST_ASSERT_EQUAL_UINT32(0U, core.count); /* extract 後清空 */

    /* 環形跨界：先推 6、導 6、再推 6 跨越尾端 */
    audio_preroll_core_push(&core, in, 6U);
    TEST_ASSERT_EQUAL_UINT32(6U, audio_preroll_core_extract(&core, out, 8U));
    audio_preroll_core_push(&core, in + 6, 6U);
    audio_preroll_core_push(&core, in, 4U); /* 覆寫最舊 2 筆 */
    TEST_ASSERT_EQUAL_UINT32(8U, audio_preroll_core_extract(&core, out, 8U));
    const int16_t expect[8] = {9, 10, 11, 12, 1, 2, 3, 4};
    TEST_ASSERT_EQUAL_INT16_ARRAY(expect, out, 8);

    /* max_count < count 時保留最新段（緊鄰開口） */
    audio_preroll_core_push(&core, in, 8U);
    TEST_ASSERT_EQUAL_UINT32(3U, audio_preroll_core_extract(&core, out, 3U));
    TEST_ASSERT_EQUAL_INT16(6, out[0]);
    TEST_ASSERT_EQUAL_INT16(8, out[2]);
}

TEST_CASE("Barge-in budget boundary (T-03-07)", "[audio_engine]")
{
    TEST_ASSERT_TRUE(audio_barge_in_within_budget(0));
    TEST_ASSERT_TRUE(audio_barge_in_within_budget(49999));
    TEST_ASSERT_FALSE(audio_barge_in_within_budget(50000)); /* 嚴格 <50ms */
    TEST_ASSERT_FALSE(audio_barge_in_within_budget(-1));
}
