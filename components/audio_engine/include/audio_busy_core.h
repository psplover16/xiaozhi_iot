#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Single audio-busy state machine (CODE_REVIEW 2026-12-12).
 * Replaces the independent is_music_playing/is_speaking flags whose
 * stale values let a finished music track stay "playing" forever and
 * let a warning beep (borrowed TTS path) interrupt TTS and open the
 * listening window. Rules:
 *  - Exactly one owner kind at a time, tagged with a generation.
 *  - TTS/music/local speech may preempt; a beep NEVER preempts and is
 *    only claimed from IDLE (caller defers and retries).
 *  - finish(gen) clears only when gen is still the current owner, so
 *    a replaced/aborted event from an older clip cannot clear the
 *    state (or cancel the window) of the clip that replaced it.
 *  - MUSIC/FILE owners are reconciled against the engine's real
 *    playing state, so natural end-of-track clears busy. */
typedef enum {
    AUDIO_BUSY_IDLE = 0,
    AUDIO_BUSY_MUSIC,
    AUDIO_BUSY_TTS,          /* cloud TTS via play_tts_mem (engine gen) */
    AUDIO_BUSY_LOCAL_SPEECH, /* synchronous local clips (owner clears) */
    AUDIO_BUSY_FILE,         /* async file prompt (reconciled) */
    AUDIO_BUSY_BEEP,         /* warning beep via play_tts_mem (engine gen) */
} audio_busy_kind_t;

typedef struct {
    audio_busy_kind_t kind;
    uint32_t gen;      /* current owner generation, 0 when idle */
    uint32_t next_gen; /* monotonic allocator for local claims */
} audio_busy_t;

static inline void audio_busy_init(audio_busy_t *s)
{
    if (s) { s->kind = AUDIO_BUSY_IDLE; s->gen = 0; s->next_gen = 0; }
}
static inline bool audio_busy_is_busy(const audio_busy_t *s)
{
    return s && s->kind != AUDIO_BUSY_IDLE;
}
static inline bool audio_busy_is_music(const audio_busy_t *s)
{
    return s && s->kind == AUDIO_BUSY_MUSIC;
}
/* Claim ownership. Returns the generation, or 0 when rejected
 * (busy and not preempting, or beep while busy). */
static inline uint32_t audio_busy_claim(audio_busy_t *s,
                                        audio_busy_kind_t kind,
                                        bool preempt)
{
    if (!s || kind == AUDIO_BUSY_IDLE) return 0;
    if (s->kind != AUDIO_BUSY_IDLE &&
        (!preempt || kind == AUDIO_BUSY_BEEP)) return 0;
    s->kind = kind;
    s->gen = ++s->next_gen;
    if (s->gen == 0) s->gen = ++s->next_gen; /* wrap: 0 means none */
    return s->gen;
}
/* Adopt an externally allocated generation (engine TTS queue) as the
 * owner identity, replacing any previous owner. */
static inline void audio_busy_adopt(audio_busy_t *s,
                                    audio_busy_kind_t kind, uint32_t gen)
{
    if (!s || kind == AUDIO_BUSY_IDLE || gen == 0) return;
    s->kind = kind;
    s->gen = gen;
}
/* Clear only if gen still owns the state. True when cleared. */
static inline bool audio_busy_finish(audio_busy_t *s, uint32_t gen)
{
    if (!s || gen == 0 || s->kind == AUDIO_BUSY_IDLE || s->gen != gen)
        return false;
    s->kind = AUDIO_BUSY_IDLE;
    s->gen = 0;
    return true;
}
/* Explicit stop: clear and invalidate any in-flight finish event. */
static inline void audio_busy_stop(audio_busy_t *s)
{
    if (!s) return;
    s->kind = AUDIO_BUSY_IDLE;
    s->gen = 0;
    s->next_gen++;
}
/* Natural end-of-track for async file/music owners. */
static inline bool audio_busy_reconcile(audio_busy_t *s, bool engine_playing)
{
    if (!s || engine_playing) return false;
    if (s->kind != AUDIO_BUSY_MUSIC && s->kind != AUDIO_BUSY_FILE)
        return false;
    s->kind = AUDIO_BUSY_IDLE;
    s->gen = 0;
    return true;
}
#ifdef __cplusplus
}
#endif
