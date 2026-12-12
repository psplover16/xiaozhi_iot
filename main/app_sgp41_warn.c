/* G-08: SGP41 warning display + beep. Priority: beep defers while
 * TTS/music/recording/barge-in is active (busy hook), OLED warning
 * shows regardless of the sound switch. Beep is a generated WAV in
 * PSRAM played via the G-07 in-memory path (no SD required). */
#include "app_bridges.h"
#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "oled_ui.h"
#include "local_recorder.h"

static const char *TAG = "sgp41_warn";
#define BEEP_RATE 16000U
#define BEEP_MS   600U /* two 200 ms tones + gap */

static bool warn_audio_busy(void)
{
    return app_voice_is_audio_busy(NULL) || local_recorder_is_running();
}

static bool play_beep(void)
{
    uint32_t frames = BEEP_RATE * BEEP_MS / 1000U;
    size_t bytes = 44U + frames * 2U;
    uint8_t *wav = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (!wav) { ESP_LOGW(TAG, "beep alloc failed"); return false; }
    memcpy(wav, "RIFF", 4);
    uint32_t riff = (uint32_t)bytes - 8U;
    memcpy(wav + 4, &riff, 4);
    memcpy(wav + 8, "WAVEfmt ", 8);
    uint32_t v32 = 16; memcpy(wav + 16, &v32, 4);
    uint16_t v16 = 1;  memcpy(wav + 20, &v16, 2); /* PCM */
    v16 = 1;           memcpy(wav + 22, &v16, 2); /* mono */
    v32 = BEEP_RATE;   memcpy(wav + 24, &v32, 4);
    v32 = BEEP_RATE * 2U; memcpy(wav + 28, &v32, 4);
    v16 = 2;           memcpy(wav + 32, &v16, 2);
    v16 = 16;          memcpy(wav + 34, &v16, 2);
    memcpy(wav + 36, "data", 4);
    v32 = frames * 2U; memcpy(wav + 40, &v32, 4);
    int16_t *pcm = (int16_t *)(wav + 44);
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t ms = i * 1000U / BEEP_RATE;
        bool tone = ms < 200U || (ms >= 300U && ms < 500U);
        pcm[i] = tone ? (int16_t)(9000.0 * sin(2.0 * M_PI * 880.0 * i / BEEP_RATE)) : 0;
    }
    /* Busy state machine: beep claims only from IDLE, so it never
     * interrupts TTS/music and never opens the listening window.
     * False (busy/failed) leaves the cooldown unconsumed for retry. */
    bool ok = app_voice_play_beep(wav, bytes);
    if (!ok) ESP_LOGW(TAG, "beep deferred (audio busy or play failed)");
    heap_caps_free(wav);
    return ok;
}

static bool on_sgp41_warn(bool warning, bool beep_due)
{
    oled_ui_set_sgp41_warning(warning);
    if (!beep_due) return false;
    ESP_LOGW(TAG, "SGP41 air-quality warning beep");
    return play_beep(); /* commit cooldown only on success */
}

void app_sgp41_warn_init(const sys_config_t *cfg)
{
    if (cfg) app_sgp41_warn_apply_cfg(cfg);
    sensor_hub_register_warn_cb(on_sgp41_warn, warn_audio_busy);
}

void app_sgp41_warn_apply_cfg(const sys_config_t *cfg)
{
    if (!cfg) return;
    sgp41_warn_cfg_t wc = {
        .voc_warn = cfg->sgp41_voc_warn,
        .nox_warn = cfg->sgp41_nox_warn,
        .sound_en = cfg->sgp41_warn_sound_en != 0,
        .cooldown_min = cfg->sgp41_warn_cooldown_min,
    };
    sensor_hub_set_warn_cfg(&wc);
}
