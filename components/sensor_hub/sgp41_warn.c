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
        /* cooldown 0: only the trigger edge beeps, never per-sample */
        bool cooldown_done = !w->has_beeped ||
            (cooldown_ms > 0 &&
             (uint32_t)(now_ms - w->last_beep_ms) >= cooldown_ms);
        if ((w->beep_pending || cooldown_done) && cooldown_done && !audio_busy) {
            r.beep_due = true;
            w->beep_pending = false;
            w->has_beeped = true;
            w->last_beep_ms = now_ms;
        } else if (cooldown_done) {
            w->beep_pending = true; /* deferred while busy */
        }
    }
    return r;
}
