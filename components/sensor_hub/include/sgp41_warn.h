#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* G-08 SGP41 warning state machine (Lin decision B).
 * Defaults VOC 250 / NOx 100 / sound on / cooldown 10 min.
 * Hysteresis fixed 10%: trigger >= threshold, clear <= 90% of it
 * (250->225, 100->90); changing thresholds recomputes clear level.
 * OLED warning persists while over threshold regardless of the
 * sound switch; sound only on first trigger or after cooldown
 * while still over. Warmup/invalid never raises a warning and
 * does not clear an active one (intermittent failure). */
typedef struct {
    uint16_t voc_warn;        /* 0 = use default 250 */
    uint16_t nox_warn;        /* 0 = use default 100 */
    bool     sound_en;
    uint16_t cooldown_min;    /* 0 = beep on every re-trigger edge only */
} sgp41_warn_cfg_t;

typedef struct {
    sgp41_warn_cfg_t cfg;
    bool     warning;
    bool     beep_pending;    /* due, not yet successfully beeped */
    uint32_t last_beep_ms;
    bool     has_beeped;
} sgp41_warn_t;

typedef struct {
    bool warning;     /* display state after this sample */
    bool beep_due;    /* caller should beep now if not busy */
    bool changed;     /* warning edge */
} sgp41_warn_result_t;

void sgp41_warn_init(sgp41_warn_t *w, const sgp41_warn_cfg_t *cfg);
void sgp41_warn_set_cfg(sgp41_warn_t *w, const sgp41_warn_cfg_t *cfg);
/* valid=false covers warmup, sensor failure and INVALID values.
 * audio_busy=true (TTS/music/recording/barge-in) defers the beep;
 * it fires on a later sample once free, still within warning. */
sgp41_warn_result_t sgp41_warn_step(sgp41_warn_t *w, uint16_t voc,
                                    uint16_t nox, bool valid,
                                    bool audio_busy, uint32_t now_ms);
/* Commit a beep ONLY after it actually played; until then beep_due
 * repeats on later samples (alloc/play failure is retried, and the
 * cooldown clock starts at the successful beep). */
void sgp41_warn_beep_done(sgp41_warn_t *w, uint32_t now_ms);
#ifdef __cplusplus
}
#endif
