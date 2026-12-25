#include "cyd_ui.h"

#include <stdarg.h>
#include <stdio.h>

#if UI_W == 800
#include "cyd_font_800.h"
#elif UI_W == 480
#include "cyd_font_480.h"
#else
#include "th_font.h"
#endif

static inline uint16_t swap(uint16_t c) { return HW_NATIVE_PIXELS ? c : (uint16_t)((c >> 8) | (c << 8)); }

void ui_fill(int x, int y, int w, int h, uint16_t color) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > UI_W) w = UI_W - x;
    if (y + h > UI_H) h = UI_H - y;
    if (w <= 0 || h <= 0) return;
    int rows = HW_BUF_PX / w;
    if (rows > h) rows = h;
    uint16_t c = swap(color);
    for (int i = 0; i < rows * w; i++) hw_buf[i] = c;
    for (int yy = y; yy < y + h; yy += rows) hw_draw(x, yy, w, yy + rows > y + h ? y + h - yy : rows);
}

static const th_font_t *font_of(ui_font_t f) {
    return f == FONT_BIG ? &font_big : f == FONT_MEDIUM ? &font_medium : &font_small;
}
int ui_font_w(ui_font_t f) { return font_of(f)->w; }
int ui_font_h(ui_font_t f) { return font_of(f)->h; }

int ui_text(int x, int y, ui_font_t f, uint16_t fg, uint16_t bg, int width, const char *fmt, ...) {
    char s[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);
    const th_font_t *ft = font_of(f);
    if (y < 0 || y + ft->h > UI_H) return x;
    uint16_t sfg = swap(fg), sbg = swap(bg);
    int x0 = x, limit = width > 0 && x0 + width < UI_W ? x0 + width : UI_W;
    for (const char *p = s; *p && x + ft->w <= limit; p++) {
        int ch = (*p < 32 || *p > 126) ? '?' : *p;
        const uint8_t *g = ft->data + (ch - 32) * ft->bytes;
        int band = HW_BUF_PX / ft->w;
        for (int r0 = 0; r0 < ft->h; r0 += band) {
            int rh = r0 + band > ft->h ? ft->h - r0 : band;
            int bit = r0 * ft->w;
            for (int i = 0; i < rh * ft->w; i++, bit++)
                hw_buf[i] = (g[bit >> 3] >> (7 - (bit & 7))) & 1 ? sfg : sbg;
            hw_draw(x, y + r0, ft->w, rh);
        }
        x += ft->w;
    }
    if (width > 0 && x < x0 + width) ui_fill(x, y, x0 + width - x, ft->h, bg);
    return x;
}

void ui_graph(int x, int y, int w, int h, const uint8_t *top, const uint16_t *colour, int grid) {
    if (x < 0 || x + w > UI_W || y < 0 || y + h > UI_H || w <= 0 || h <= 0) return;
    int rows = HW_BUF_PX / w;
    for (int r0 = 0; r0 < h; r0 += rows) {
        int rh = r0 + rows > h ? h - r0 : rows;
        uint16_t *p = hw_buf;
        for (int r = r0; r < r0 + rh; r++) {
            int up = h - r;     /* 1 on the bottom row */
            uint16_t back = swap(grid && up % grid == 0 ? C_GRID : C_PANEL);
            for (int i = 0; i < w; i++) *p++ = top[i] >= up ? swap(colour[i]) : back;
        }
        hw_draw(x, y + r0, w, rh);
    }
}
