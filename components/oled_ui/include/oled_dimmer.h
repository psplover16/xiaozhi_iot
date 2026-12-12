#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* T-04-03: three-level contrast from lux (decision: <20 -> 0x10,
 * 20..300 -> 0x7F, >300 -> 0xFF) with hysteresis: a lux band around
 * each threshold plus 3 s candidate stability, so passing shadows
 * never flicker the panel or spam I2C 0x81 commands. */
#define OLED_DIMMER_CONTRAST_DARK   0x10U
#define OLED_DIMMER_CONTRAST_INDOOR 0x7FU
#define OLED_DIMMER_CONTRAST_BRIGHT 0xFFU
#define OLED_DIMMER_STABLE_MS       3000U

typedef struct {
    uint8_t  level;          /* 0 dark, 1 indoor, 2 bright */
    uint8_t  candidate;
    uint32_t candidate_since_ms;
    bool     initialized;
} oled_dimmer_t;

void    oled_dimmer_init(oled_dimmer_t *d);
/* Pure step (host-testable). Returns new contrast when it changes,
 * else -1. now_ms is monotonic milliseconds. */
int     oled_dimmer_step(oled_dimmer_t *d, uint32_t lux, uint32_t now_ms);
uint8_t oled_dimmer_contrast(const oled_dimmer_t *d);
/* Device entry: feeds lux, sends 0x81 only on an actual change. */
void    oled_dimmer_update_lux(uint32_t lux);
/* auto_dimming_en wiring: disabled restores indoor contrast and
 * ignores lux; re-enabling re-applies from the next sample. */
void    oled_dimmer_set_enabled(bool enabled);
#ifdef __cplusplus
}
#endif
