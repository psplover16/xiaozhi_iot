#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* T-04-01: 16x24 digits + ':'; layout = 3 pages x 16 cols, SSD1306
 * native (byte = 8 vertical pixels, LSB = top). 11*48 = 528 bytes. */
extern const uint8_t font_16x24_digits[11][48];
void ssd1306_draw_char_16x24(uint8_t x, uint8_t y, char c);

/* T-04-02: five-state Xiaozhi icons, 16x16, 2 frames each
 * (toggle frame every 500ms). Same page-major layout as digits. */
typedef enum {
    XIAOZHI_ICON_IDLE = 0,
    XIAOZHI_ICON_LISTENING,
    XIAOZHI_ICON_THINKING,
    XIAOZHI_ICON_SPEAKING,
    XIAOZHI_ICON_RECORDING,
    XIAOZHI_ICON_COUNT
} xiaozhi_icon_t;
extern const uint8_t xiaozhi_icons[XIAOZHI_ICON_COUNT][2][32];
void ssd1306_draw_xiaozhi_icon(uint8_t x, uint8_t y, xiaozhi_icon_t icon, uint8_t frame);
#ifdef __cplusplus
}
#endif
