#include "sgp41_warn.h"
#include <stddef.h>

static sgp41_warn_cfg_t normalize(const sgp41_warn_cfg_t *cfg)
{
    sgp41_warn_cfg_t c = {250, 100, true, 10};
    if (cfg) c = *cfg;
    if (c.voc_warn == 0) c.voc_warn = 250;
    if (c.nox_warn == 0) c.nox_warn = 100;
    if (c.voc_warn > 500) c.voc_warn = 500;
    if (c.nox_warn > 500) c.nox_warn = 500;
    return c;
}

void sgp41_warn_init(sgp41_warn_t *w, const sgp41_warn_cfg_t *cfg)
{
    if (!w) return;
    w->cfg = normalize(cfg);
    w->warning = false;
    w->beep_pending = false;
    w->last_beep_ms = 0;
    w->has_beeped = false;
}

void sgp41_warn_set_cfg(sgp41_warn_t *w, const sgp41_warn_cfg_t *cfg)
{
    if (!w) return;
    w->cfg = normalize(cfg); /* warning state kept; next sample re-evals */
}

sgp41_warn_result_t sgp41_warn_step(sgp41_warn_t *w, uint16_t voc,
                                    uint16_t nox, bool valid,
                                    bool audio_busy, uint32_t now_ms)
{
    sgp41_warn_result_t r = {false, false, false};
    if (!w) return r;
    if (!valid) { /* warmup/failure: no false alarm, keep state */
        r.warning = w->warning;
        return r;
    }
    bool over = voc >= w->cfg.voc_warn || nox >= w->cfg.nox_warn;
    bool clear = voc <= (uint16_t)(w->cfg.voc_warn * 9U / 10U) &&
                 nox <= (uint16_t)(w->cfg.nox_warn * 9U / 10U);
    if (!w->warning && over) {
        w->warning = true;
        r.changed = true;
        w->beep_pending = true;
    } else if (w->warning && clear) {
        w->warning = false;
        r.changed = true;
        w->beep_pending = false;
    }
    r.warning = w->warning;
    if (w->warning && w->cfg.sound_en) {
        uint32_t cooldown_ms = (uint32_t)w->cfg.cooldown_min * 60000U;
        uint32_t elapsed = (uint32_t)(now_ms - w->last_beep_ms);
        /* Edge beep (pending): first trigger, cooldown=0 re-trigger,
         * or cooldown elapsed. Repeat beep while still over: only
         * after a nonzero cooldown. cooldown=0 therefore beeps on
         * every re-trigger edge but never per-sample (audit fix). */
        bool edge_due = w->beep_pending &&
            (!w->has_beeped || cooldown_ms == 0U || elapsed >= cooldown_ms);
        bool repeat_due = w->has_beeped && cooldown_ms > 0U &&
                          elapsed >= cooldown_ms;
        if ((edge_due || repeat_due) && !audio_busy) {
            /* Do NOT commit here: caller reports actual beep success
             * via sgp41_warn_beep_done; failure retries next sample. */
            r.beep_due = true;
        } else if (repeat_due) {
            w->beep_pending = true; /* deferred while busy */
        }
    }
    return r;
}

void sgp41_warn_beep_done(sgp41_warn_t *w, uint32_t now_ms)
{
    if (!w) return;
    w->beep_pending = false;
    w->has_beeped = true;
    w->last_beep_ms = now_ms;
}
