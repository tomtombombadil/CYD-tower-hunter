/* The displays: SPI panels, and the 5.0" board's RGB panel. */
#include <stdlib.h>
#include <string.h>

#include "cyd_board.h"
#include "cyd_drivers.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifndef PANEL_RGB
#include "driver/spi_master.h"

static spi_device_handle_t lcd;

/* Start-up sequences: command, argument count (| DELAY: a byte of 5 ms units
 * follows the arguments), arguments. Register values are from LovyanGFX
 * (github.com/lovyan03/LovyanGFX, BSD licence), which these boards are known
 * to work with. */
#define DELAY 0x80
static const uint8_t init_seq[] = {
#if defined(PANEL_ILI9341)
    0xEF, 3, 0x03, 0x80, 0x02,
    0xCF, 3, 0x00, 0xC1, 0x30,
    0xED, 4, 0x64, 0x03, 0x12, 0x81,
    0xE8, 3, 0x85, 0x00, 0x78,
    0xCB, 5, 0x39, 0x2C, 0x00, 0x34, 0x02,
    0xF7, 1, 0x20,
    0xEA, 2, 0x00, 0x00,
    0xC0, 1, 0x23,
    0xC1, 1, 0x10,
    0xC5, 2, 0x3E, 0x28,
    0xC7, 1, 0x86,
    0xB1, 2, 0x00, 0x13,
    0xF2, 1, 0x00,
    0x26, 1, 0x01,
    0xE0, 15, 0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1, 0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00,
    0xE1, 15, 0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1, 0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F,
    0xB6, 3, 0x08, 0xC2, 0x27,
#elif defined(PANEL_ST7789)
    0xB7, 1, 0x35,
    0xBB, 1, 0x28,
    0xC0, 1, 0x0C,
    0xC2, 2, 0x01, 0xFF,
    0xC3, 1, 0x10,
    0xC4, 1, 0x20,
    0xD0, 2, 0xA4, 0xA1,
    0xB0, 2, 0x00, 0xC0,
    0xE0, 14, 0xD0, 0x00, 0x02, 0x07, 0x0A, 0x28, 0x32, 0x44, 0x42, 0x06, 0x0E, 0x12, 0x14, 0x17,
    0xE1, 14, 0xD0, 0x00, 0x02, 0x07, 0x0A, 0x28, 0x31, 0x54, 0x47, 0x0E, 0x1C, 0x17, 0x1B, 0x1E,
#elif defined(PANEL_ST7789P3)
    0xB2, 5, 0x0C, 0x0C, 0x00, 0x33, 0x33,
    0xB7, 1, 0x56,
    0xBB, 1, 0x1D,
    0xC0, 1, 0x2C,
    0xC2, 1, 0x01,
    0xC3, 1, 0x0F,
    0xC6, 1, 0x0F,
    0xD0, 1, 0xA7,
    0xD0, 2, 0xA4, 0xA1,
    0xD6, 1, 0xA1,
    0xE0, 14, 0xF0, 0x02, 0x07, 0x05, 0x06, 0x14, 0x2F, 0x54, 0x46, 0x38, 0x13, 0x11, 0x2E, 0x35,
    0xE1, 14, 0xF0, 0x08, 0x0C, 0x0C, 0x09, 0x05, 0x2F, 0x43, 0x46, 0x36, 0x10, 0x12, 0x2C, 0x32,
#elif defined(PANEL_ST7796)
    0xF0, 1, 0xC3,
    0xF0, 1, 0x96,
    0xB4, 1, 0x01,
    0xB6, 3, 0x80, 0x22, 0x3B,
    0xE8, 8, 0x40, 0x8A, 0x00, 0x00, 0x29, 0x19, 0xA5, 0x33,
    0xC1, 1, 0x06,
    0xC2, 1, 0xA7,
    0xC5, 1 | DELAY, 0x18, 24,
    0xE0, 14, 0xF0, 0x09, 0x0B, 0x06, 0x04, 0x15, 0x2F, 0x54, 0x42, 0x3C, 0x17, 0x14, 0x18, 0x1B,
    0xE1, 14 | DELAY, 0xE0, 0x09, 0x0B, 0x06, 0x04, 0x03, 0x2B, 0x43, 0x42, 0x3B, 0x16, 0x14, 0x17, 0x1B, 24,
    0xF0, 1, 0x3C,
    0xF0, 1, 0x69,
#endif
    0x3A, 1, 0x55,              /* 16 bits a pixel */
    0x11, 0 | DELAY, 26,        /* sleep out */
    0x38, 0,                    /* idle mode off */
    0x00,
};

/* Synchronous, so the DC pin can simply be set around each transfer. */
static void lcd_send(bool data, const void *p, size_t n) {
    if (!n) return;
    spi_transaction_t t = {.length = n * 8};
    if (n <= 4) {
        t.flags = SPI_TRANS_USE_TXDATA;
        memcpy(t.tx_data, p, n);
    } else {
        t.tx_buffer = p;        /* must be DMA capable: hw_buf */
    }
    gpio_set_level(PIN_LCD_DC, data);
    ESP_ERROR_CHECK(spi_device_polling_transmit(lcd, &t));
}

static void lcd_cmd(uint8_t cmd, const uint8_t *args, size_t n) {
    lcd_send(false, &cmd, 1);
    if (n > 4) {
        memcpy(hw_buf, args, n);
        args = (const uint8_t *)hw_buf;
    }
    lcd_send(true, args, n);
}

void hw_draw(int x, int y, int w, int h) {
    int x1 = x + w - 1, y1 = y + h - 1;
    /* Hold the bus, so a touch read can't land in the middle of a window. */
    spi_device_acquire_bus(lcd, portMAX_DELAY);
    lcd_cmd(0x2A, (uint8_t[]){x >> 8, x, x1 >> 8, x1}, 4);
    lcd_cmd(0x2B, (uint8_t[]){y >> 8, y, y1 >> 8, y1}, 4);
    lcd_cmd(0x2C, NULL, 0);
    lcd_send(true, hw_buf, (size_t)w * h * 2);
    spi_device_release_bus(lcd);
}

void hw_panel_opts(const hw_panel_opts_t *o) {
    /* Landscape: MV | MX | MH; turned half way round: MV | MY | ML. */
    uint8_t mad = o->rotate180 ? 0x20 | 0x80 | 0x10 : 0x20 | 0x40 | 0x04;
    if (PANEL_BGR != o->swap_rb) mad |= 0x08;
    spi_device_acquire_bus(lcd, portMAX_DELAY);
    lcd_cmd(0x36, &mad, 1);
    lcd_cmd(PANEL_INVERT != o->invert ? 0x21 : 0x20, NULL, 0);
    spi_device_release_bus(lcd);
}

void lcd_init(void) {
    hw_buf = heap_caps_malloc(HW_BUF_PX * 2, MALLOC_CAP_DMA);
    if (!hw_buf) abort();
    gpio_config_t out = {.pin_bit_mask = 1ULL << PIN_LCD_DC, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
    spi_bus_config_t bus = {.mosi_io_num = PIN_LCD_MOSI,
                            .miso_io_num = PIN_LCD_MISO,
                            .sclk_io_num = PIN_LCD_SCLK,
                            .quadwp_io_num = -1,
                            .quadhd_io_num = -1,
                            .max_transfer_sz = HW_BUF_PX * 2};
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    spi_device_interface_config_t dev = {.clock_speed_hz = LCD_HZ, .mode = 0, .spics_io_num = PIN_LCD_CS,
                                         .queue_size = 1, .flags = SPI_DEVICE_HALFDUPLEX};
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dev, &lcd));
    lcd_cmd(0x01, NULL, 0);     /* software reset */
    vTaskDelay(pdMS_TO_TICKS(150));
    for (const uint8_t *p = init_seq; *p;) {
        uint8_t cmd = *p++, n = *p++, args = n & 0x7f;
        lcd_cmd(cmd, p, args);
        p += args;
        if (n & DELAY) vTaskDelay(pdMS_TO_TICKS(*p++ * 5));
    }
    lcd_cmd(0x29, NULL, 0);     /* display on; the backlight is still off */
}

#else /* PANEL_RGB */
/* 800x480 with no memory of its own: the S3 must send every pixel, all the
 * time, and a late one shifts the picture sideways. So the frame buffer in
 * PSRAM goes out through two buffers in internal RAM, and core 1 does nothing
 * but refill them. The radio and the app stay on core 0: PHY calibration
 * holds its interrupts off for longer than the picture can wait. */
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_timer.h"
#include "freertos/semphr.h"

static esp_lcd_panel_handle_t panel;

/* The panel's sixteen data lines run next to the antenna and drown weak
 * signals. After each frame they rest for two milliseconds (the blanking
 * below); a 1 ms capture fits in there if it starts promptly. */
static SemaphoreHandle_t frame_end;
static volatile int64_t frame_end_us;
static bool quiet = true;

static bool on_vsync(esp_lcd_panel_handle_t p, const esp_lcd_rgb_panel_event_data_t *e, void *ctx) {
    (void)p; (void)e; (void)ctx;
    BaseType_t woken = pdFALSE;
    frame_end_us = esp_timer_get_time();
    xSemaphoreGiveFromISR(frame_end, &woken);
    return woken == pdTRUE;
}

void hw_quiet(bool on) { quiet = on; }

/* aim_us >= 0: also wait for a frame that ends near that phase of 5 ms, close
 * enough for the sync signals to fall inside the capture. */
void cyd_wait_quiet(int aim_us) {
    if (!quiet || !frame_end) return;
    for (int tries = 0; tries < 12; tries++) {
        xSemaphoreTake(frame_end, 0);
        if (!xSemaphoreTake(frame_end, pdMS_TO_TICKS(100))) return;
        int64_t now = esp_timer_get_time();
        if (now - frame_end_us >= 400) continue;    /* woken too late */
        int off = aim_us < 0 ? 0 : (int)((now - aim_us + 10002500) % 5000) - 2500;
        if (off > -350 && off < 350) return;
    }
}

void hw_draw(int x, int y, int w, int h) {
    /* Copies hw_buf into the frame buffer before it returns. */
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel, x, y, x + w, y + h, hw_buf));
}

void hw_panel_opts(const hw_panel_opts_t *o) {
    bool turn = o->rotate180 != PANEL_TURNED;
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, turn, turn));
}

#define BOUNCE_LINES 16         /* 1 ms of picture each; divides UI_H */

/* Runs on core 1: the driver's interrupts stay on the core that makes it. */
static void panel_task(void *arg) {
    esp_lcd_rgb_panel_config_t cfg = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {.pclk_hz = 13 * 1000 * 1000,
                    .h_res = UI_W, .v_res = UI_H,
                    .hsync_pulse_width = 4, .hsync_back_porch = 8, .hsync_front_porch = 4,
                    .vsync_pulse_width = 4, .vsync_back_porch = 30, .vsync_front_porch = 10,
                    .flags = {.hsync_idle_low = 1, .vsync_idle_low = 1, .pclk_active_neg = 1}},
        .data_width = 16,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = 1,
        .bounce_buffer_size_px = UI_W * BOUNCE_LINES,
        .hsync_gpio_num = 39, .vsync_gpio_num = 41, .de_gpio_num = 40, .pclk_gpio_num = 42, .disp_gpio_num = -1,
        .data_gpio_nums = {8, 3, 46, 9, 1,          /* B0-B4 */
                           5, 6, 7, 15, 16, 4,      /* G0-G5 */
                           45, 48, 47, 21, 14},     /* R0-R4 */
        .flags = {.fb_in_psram = 1},
    };
    ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&cfg, &panel));
    esp_lcd_rgb_panel_event_callbacks_t events = {.on_vsync = on_vsync};
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(panel, &events, NULL));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    xTaskNotifyGive((TaskHandle_t)arg);
    vTaskDelete(NULL);
}

void lcd_init(void) {
    hw_buf = heap_caps_malloc(HW_BUF_PX * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!hw_buf) abort();
    frame_end = xSemaphoreCreateBinary();
    if (!frame_end) abort();
    if (xTaskCreatePinnedToCore(panel_task, "panel", 4096, xTaskGetCurrentTaskHandle(), 5, NULL, 1) != pdPASS) abort();
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}
#endif
