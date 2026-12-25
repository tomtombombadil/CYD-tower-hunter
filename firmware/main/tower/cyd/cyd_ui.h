/* Drawing for the CYD app. Layouts are written for a 320-pixel-wide screen and
 * scaled by S(): 1.5 on the 480x320 boards and 2 on the 800x480 one, with fonts
 * to match. X() spreads columns over the whole width. */
#pragma once
#include "cyd_hw.h"

#if UI_W == 800
#define S(v) ((v) * 2)
#else
#define S(v) ((v) * UI_W / 320)
#endif
#define X(v) ((v) * UI_W / 320)

#define RGB(r, g, b) ((uint16_t)((((r) & 0xf8) << 8) | (((g) & 0xfc) << 3) | ((b) >> 3)))
#define C_BLACK RGB(0, 0, 0)
#define C_WHITE RGB(255, 255, 255)
#define C_DIM RGB(140, 140, 140)
#define C_GREEN RGB(60, 230, 90)
#define C_AMBER RGB(255, 180, 0)
#define C_RED RGB(255, 60, 50)
#define C_CYAN RGB(60, 200, 255)
#define C_PANEL RGB(36, 40, 48)
#define C_GRID RGB(56, 60, 68)

typedef enum { FONT_SMALL, FONT_MEDIUM, FONT_BIG } ui_font_t;

void ui_fill(int x, int y, int w, int h, uint16_t color);
/* Draws text and pads with bg up to `width` pixels if > 0. Returns the end x. */
int ui_text(int x, int y, ui_font_t font, uint16_t fg, uint16_t bg, int width, const char *fmt, ...)
    __attribute__((format(printf, 7, 8)));
int ui_font_w(ui_font_t font);
int ui_font_h(ui_font_t font);

/* A filled graph: top[x] is the height in pixels of column x, colour[x] its
 * colour. Horizontal grid lines every `grid` pixels from the bottom (0: none).
 * Composed in memory, so it never flickers. */
void ui_graph(int x, int y, int w, int h, const uint8_t *top, const uint16_t *colour, int grid);
