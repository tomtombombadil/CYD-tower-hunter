/* Minimal ST7789 drawing for the Waveshare ESP32-C6-LCD-1.47 (172 x 320),
 * used in landscape: 320 wide, 172 tall. */
#pragma once
#include <stdint.h>

#define UI_W 320
#define UI_H 172

#define RGB(r, g, b) ((uint16_t)((((r) & 0xf8) << 8) | (((g) & 0xfc) << 3) | ((b) >> 3)))
#define C_BLACK RGB(0, 0, 0)
#define C_WHITE RGB(255, 255, 255)
#define C_DIM RGB(90, 90, 90)
#define C_GREEN RGB(60, 230, 90)
#define C_AMBER RGB(255, 180, 0)
#define C_RED RGB(255, 60, 50)
#define C_CYAN RGB(60, 200, 255)
#define C_BAR_BG RGB(30, 30, 30)

typedef enum { FONT_SMALL, FONT_MEDIUM, FONT_BIG } ui_font_t;

void ui_init(void);
void ui_fill(int x, int y, int w, int h, uint16_t color);
/* Draws text; returns the x after it. Pads with bg up to `width` pixels if > 0. */
int ui_text(int x, int y, ui_font_t font, uint16_t fg, uint16_t bg, int width, const char *fmt, ...);
int ui_font_w(ui_font_t font);
int ui_font_h(ui_font_t font);
