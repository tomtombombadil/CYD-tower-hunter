#include "th_ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "th_font.h"

/* Waveshare ESP32-C6-LCD-1.47 wiring */
#define PIN_MOSI 6
#define PIN_SCLK 7
#define PIN_CS 14
#define PIN_DC 15
#define PIN_RST 21
#define PIN_BL 22
#define LCD_HOST SPI2_HOST
#define PANEL_GAP 34 /* the 172-px side sits 34 px into the controller's 240 */

static esp_lcd_panel_handle_t panel;
#define BUF_PX (UI_W * 8)
static uint16_t *buf; /* one band of pixels, byte-swapped RGB565, DMA-capable */
static SemaphoreHandle_t done;

/* The SPI transfer reads buf by DMA after draw_bitmap returns: wait for it. */
static bool on_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx) {
    (void)io; (void)e; (void)ctx;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(done, &woken);
    return woken == pdTRUE;
}
static void draw(int x0, int y0, int x1, int y1) {
    esp_lcd_panel_draw_bitmap(panel, x0, y0, x1, y1, buf);
    xSemaphoreTake(done, portMAX_DELAY);
}

static inline uint16_t swap(uint16_t c) { return (uint16_t)((c >> 8) | (c << 8)); }

void ui_init(void) {
    buf = heap_caps_malloc(BUF_PX * 2, MALLOC_CAP_DMA);
    gpio_config_t bl = {.pin_bit_mask = 1ULL << PIN_BL, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&bl);
    gpio_set_level(PIN_BL, 1);
    spi_bus_config_t bus = {
        .mosi_io_num = PIN_MOSI, .miso_io_num = -1, .sclk_io_num = PIN_SCLK,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = BUF_PX * 2,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = PIN_DC, .cs_gpio_num = PIN_CS, .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8, .spi_mode = 0, .trans_queue_depth = 4,
        .on_color_trans_done = on_done,
    };
    done = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &io));
    esp_lcd_panel_dev_config_t dev = {.reset_gpio_num = PIN_RST, .bits_per_pixel = 16,
                                      .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB};
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &dev, &panel));
    esp_lcd_panel_reset(panel);
    esp_lcd_panel_init(panel);
    esp_lcd_panel_invert_color(panel, true);
    esp_lcd_panel_swap_xy(panel, true);   /* landscape */
    esp_lcd_panel_mirror(panel, true, false);
    esp_lcd_panel_set_gap(panel, 0, PANEL_GAP);
    esp_lcd_panel_disp_on_off(panel, true);
    ui_fill(0, 0, UI_W, UI_H, C_BLACK);
}

void ui_fill(int x, int y, int w, int h, uint16_t color) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > UI_W) w = UI_W - x;
    if (y + h > UI_H) h = UI_H - y;
    if (w <= 0 || h <= 0) return;
    int rows = (int)(BUF_PX) / w;
    uint16_t c = swap(color);
    for (int i = 0; i < rows * w; i++) buf[i] = c;
    for (int yy = y; yy < y + h; yy += rows) {
        int hh = yy + rows > y + h ? y + h - yy : rows;
        draw(x, yy, x + w, yy + hh);
    }
}

static const th_font_t *font_of(ui_font_t f) {
    return f == FONT_BIG ? &font_big : f == FONT_MEDIUM ? &font_medium : &font_small;
}
int ui_font_w(ui_font_t f) { return font_of(f)->w; }
int ui_font_h(ui_font_t f) { return font_of(f)->h; }

int ui_text(int x, int y, ui_font_t f, uint16_t fg, uint16_t bg, int width, const char *fmt, ...) {
    char s[48];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);
    const th_font_t *ft = font_of(f);
    uint16_t sfg = swap(fg), sbg = swap(bg);
    int x0 = x;
    for (const char *p = s; *p && x + ft->w <= UI_W; p++) {
        int ch = (*p < 32 || *p > 126) ? '?' : *p;
        const uint8_t *g = ft->data + (ch - 32) * ft->bytes;
        /* Glyph rows in bands that fit the buffer. */
        int band = (int)(BUF_PX) / ft->w;
        for (int r0 = 0; r0 < ft->h; r0 += band) {
            int rh = r0 + band > ft->h ? ft->h - r0 : band;
            for (int r = 0; r < rh; r++)
                for (int c = 0; c < ft->w; c++) {
                    int bit = (r0 + r) * ft->w + c;
                    buf[r * ft->w + c] = (g[bit >> 3] >> (7 - (bit & 7))) & 1 ? sfg : sbg;
                }
            draw(x, y + r0, x + ft->w, y + r0 + rh);
        }
        x += ft->w;
    }
    if (width > 0 && x < x0 + width) ui_fill(x, y, x0 + width - x, ft->h, bg);
    return x;
}
