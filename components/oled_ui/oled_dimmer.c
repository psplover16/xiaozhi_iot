#include "oled_dimmer.h"
#include <stddef.h>
#ifndef OLED_DIMMER_HOST_TEST
#include "esp_timer.h"
#include "oled_ssd1306.h"
#endif

/* Hysteresis bands: leave dark above 23, re-enter below 17;
 * leave indoor to bright above 330, return below 270. */
static uint8_t level_for(const oled_dimmer_t *d, uint32_t lux)
{
    switch (d->level) {
    case 0:  return (lux > 330U) ? 2 : (lux > 23U) ? 1 : 0;
    case 2:  return (lux < 17U) ? 0 : (lux < 270U) ? 1 : 2;
    default: return (lux > 330U) ? 2 : (lux < 17U) ? 0 : 1;
    }
}

static uint8_t contrast_of(uint8_t level)
{
    return level == 0 ? OLED_DIMMER_CONTRAST_DARK
         : level == 2 ? OLED_DIMMER_CONTRAST_BRIGHT
                      : OLED_DIMMER_CONTRAST_INDOOR;
}

void oled_dimmer_init(oled_dimmer_t *d)
{
    if (d == NULL) return;
    d->level = 1;
    d->candidate = 1;
    d->candidate_since_ms = 0;
    d->initialized = false;
}

int oled_dimmer_step(oled_dimmer_t *d, uint32_t lux, uint32_t now_ms)
{
    if (d == NULL) return -1;
    if (!d->initialized) {
        /* First sample applies immediately (no 3 s wait at boot). */
        d->initialized = true;
        d->level = (lux < 20U) ? 0 : (lux > 300U) ? 2 : 1;
        d->candidate = d->level;
        d->candidate_since_ms = now_ms;
        return contrast_of(d->level);
    }
    uint8_t want = level_for(d, lux);
    if (want == d->level) {
        d->candidate = want;
        d->candidate_since_ms = now_ms;
        return -1;
    }
    if (want != d->candidate) {
        d->candidate = want;
        d->candidate_since_ms = now_ms;
        return -1;
    }
    if ((uint32_t)(now_ms - d->candidate_since_ms) >= OLED_DIMMER_STABLE_MS) {
        d->level = want;
        return contrast_of(d->level);
    }
    return -1;
}

uint8_t oled_dimmer_contrast(const oled_dimmer_t *d)
{
    return d ? contrast_of(d->level) : OLED_DIMMER_CONTRAST_INDOOR;
}

#ifndef OLED_DIMMER_HOST_TEST
static oled_dimmer_t s_dimmer;
static bool s_dimmer_ready;
static bool s_dimmer_enabled = true;

void oled_dimmer_set_enabled(bool enabled)
{
    if (enabled == s_dimmer_enabled && s_dimmer_ready) return;
    s_dimmer_enabled = enabled;
    oled_dimmer_init(&s_dimmer); /* next sample applies immediately */
    s_dimmer_ready = true;
    if (!enabled && oled_ssd1306_is_online())
        (void)oled_ssd1306_set_contrast(OLED_DIMMER_CONTRAST_INDOOR);
}

void oled_dimmer_update_lux(uint32_t lux)
{
    if (!s_dimmer_enabled) return;
    if (!s_dimmer_ready) {
        oled_dimmer_init(&s_dimmer);
        s_dimmer_ready = true;
    }
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    int c = oled_dimmer_step(&s_dimmer, lux, now_ms);
    if (c >= 0 && oled_ssd1306_is_online()) {
        (void)oled_ssd1306_set_contrast((uint8_t)c); /* 0x81 + value */
    }
}
#endif
