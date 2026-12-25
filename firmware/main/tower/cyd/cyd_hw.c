/* Display, touch, BOOT button and storage for the CYD boards (cyd_board.h). */
#include "cyd_hw.h"

#include <stdlib.h>
#include <string.h>

#include "burst_serial.h"
#include "cyd_board.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

#define LCD_HOST SPI2_HOST
#define LCD_HZ (40 * 1000 * 1000)
#define HOLD_MS 700

uint16_t *hw_buf;
static spi_device_handle_t lcd;
static QueueHandle_t events;

/* --- panel --------------------------------------------------------------- */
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

/* --- touch (XPT2046) ------------------------------------------------------ */
#if TP_SOFT_SPI
static int tp_xfer(uint8_t cmd) {
    for (int bit = 7; bit >= 0; bit--) {
        gpio_set_level(PIN_TP_MOSI, (cmd >> bit) & 1);
        esp_rom_delay_us(1);
        gpio_set_level(PIN_TP_SCLK, 1);
        esp_rom_delay_us(1);
        gpio_set_level(PIN_TP_SCLK, 0);
    }
    gpio_set_level(PIN_TP_MOSI, 0);
    unsigned v = 0;
    for (int bit = 0; bit < 16; bit++) {
        gpio_set_level(PIN_TP_SCLK, 1);
        esp_rom_delay_us(1);
        v = v << 1 | (unsigned)gpio_get_level(PIN_TP_MISO);
        gpio_set_level(PIN_TP_SCLK, 0);
        esp_rom_delay_us(1);
    }
    return (v >> 3) & 0xfff;
}
static void tp_select(bool on) { gpio_set_level(PIN_TP_CS, !on); }
static void tp_init(void) {
    gpio_config_t out = {.pin_bit_mask = 1ULL << PIN_TP_CS | 1ULL << PIN_TP_SCLK | 1ULL << PIN_TP_MOSI,
                         .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
    gpio_set_level(PIN_TP_CS, 1);
    gpio_set_level(PIN_TP_SCLK, 0);
    gpio_config_t in = {.pin_bit_mask = 1ULL << PIN_TP_MISO, .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
}
#else
static spi_device_handle_t tp;
static int tp_xfer(uint8_t cmd) {
    spi_transaction_t t = {.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA, .length = 24, .tx_data = {cmd}};
    if (spi_device_polling_transmit(tp, &t) != ESP_OK) return 0;
    return ((t.rx_data[1] << 8 | t.rx_data[2]) >> 3) & 0xfff;
}
static void tp_select(bool on) {
    if (on) spi_device_acquire_bus(tp, portMAX_DELAY);
    else spi_device_release_bus(tp);
}
static void tp_init(void) {
    /* 1 MHz: the larger panels need the settling time. */
    spi_device_interface_config_t dev = {.clock_speed_hz = 1000 * 1000, .mode = 0, .spics_io_num = PIN_TP_CS,
                                         .queue_size = 1};
    ESP_ERROR_CHECK(spi_bus_add_device(LCD_HOST, &dev, &tp));
}
#endif

static int median(int *v, int n) {
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && v[j] < v[j - 1]; j--) { int t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
    return v[n / 2];
}

static bool tp_read(int *x, int *y) {
    /* The IRQ pin is low while the panel is pressed; no SPI traffic otherwise. */
    if (gpio_get_level(PIN_TP_IRQ)) return false;
    enum { N = 7 };
    int xs[N], ys[N], nx = 0, ny = 0, pressed = 0;
    tp_select(true);
    for (int i = 0; i < N; i++) {
        int z1 = tp_xfer(0xB1), z2 = tp_xfer(0xC1), rx = tp_xfer(0xD1), ry = tp_xfer(0x91);
        if (z1 + 4095 - z2 >= 400) pressed++;
        if (rx > 128 && rx <= 3968) xs[nx++] = rx;
        if (ry > 128 && ry <= 3968) ys[ny++] = ry;
    }
    tp_xfer(0x90);              /* power down, IRQ enabled */
    tp_select(false);
    if (pressed < 4 || nx < 3 || ny < 3) return false;
    *x = median(xs, nx);
    *y = median(ys, ny);
    return true;
}

/* One event per press: a touch after two good readings, a BOOT tap on
 * release, a BOOT hold after HOLD_MS. */
static void input_task(void *arg) {
    (void)arg;
    int64_t down = 0;
    bool held = false, touched = false;
    int good = 0, bad = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10));
        int64_t now = esp_timer_get_time() / 1000;
        bool pressed = gpio_get_level(PIN_BOOT) == 0;
        if (pressed && !down) { down = now; held = false; }
        if (pressed && !held && now - down >= HOLD_MS) {
            xQueueSend(events, (&(hw_event_t){.type = EV_HOLD}), 0);
            held = true;
        }
        if (!pressed && down) {
            if (!held && now - down >= 30) xQueueSend(events, (&(hw_event_t){.type = EV_TAP}), 0);
            down = 0;
        }
        int x, y;
        if (tp_read(&x, &y)) {
            bad = 0;
            if (!touched && ++good >= 2) {
                xQueueSend(events, (&(hw_event_t){EV_TOUCH, (int16_t)x, (int16_t)y}), 0);
                touched = true;
            }
        } else {
            good = 0;
            if (touched && ++bad >= 4) { touched = false; bad = 0; }
        }
    }
}

bool hw_event(hw_event_t *ev) { return xQueueReceive(events, ev, 0) == pdTRUE; }

/* --- start-up -------------------------------------------------------------- */
void hw_init(const hw_panel_opts_t *opts) {
    hw_buf = heap_caps_malloc(HW_BUF_PX * 2, MALLOC_CAP_DMA);
    if (!hw_buf) abort();
    gpio_config_t out = {.pin_bit_mask = 1ULL << PIN_LCD_DC | 1ULL << PIN_LCD_BL | 1ULL << PIN_LED_OR_AMP |
                                         1ULL << PIN_SPEAKER | 1ULL << PIN_TP_CS,
                         .mode = GPIO_MODE_OUTPUT};
    gpio_set_level(PIN_TP_CS, 1);
    gpio_set_level(PIN_LED_OR_AMP, 1);
    gpio_set_level(PIN_LCD_BL, 0);  /* dark until the first screen is drawn */
    gpio_set_level(PIN_SPEAKER, 0);
    gpio_config(&out);
    gpio_config_t in = {.pin_bit_mask = 1ULL << PIN_TP_IRQ, .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
    gpio_config_t boot = {.pin_bit_mask = 1ULL << PIN_BOOT, .mode = GPIO_MODE_INPUT, .pull_up_en = 1};
    gpio_config(&boot);

    spi_bus_config_t bus = {.mosi_io_num = PIN_LCD_MOSI,
                            .miso_io_num = TP_SOFT_SPI ? -1 : PIN_LCD_MISO,
                            .sclk_io_num = PIN_LCD_SCLK,
                            .quadwp_io_num = -1,
                            .quadhd_io_num = -1,
                            .max_transfer_sz = HW_BUF_PX * 2};
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));
    spi_device_interface_config_t dev = {.clock_speed_hz = LCD_HZ, .mode = 0, .spics_io_num = PIN_LCD_CS,
                                         .queue_size = 1, .flags = SPI_DEVICE_HALFDUPLEX};
    ESP_ERROR_CHECK(spi_bus_add_device(LCD_HOST, &dev, &lcd));
    tp_init();

    lcd_cmd(0x01, NULL, 0);     /* software reset */
    vTaskDelay(pdMS_TO_TICKS(150));
    for (const uint8_t *p = init_seq; *p;) {
        uint8_t cmd = *p++, n = *p++, args = n & 0x7f;
        lcd_cmd(cmd, p, args);
        p += args;
        if (n & DELAY) vTaskDelay(pdMS_TO_TICKS(*p++ * 5));
    }
    hw_panel_opts(opts);
    memset(hw_buf, 0, HW_BUF_PX * 2);
    for (int y = 0; y < UI_H; y += 8) hw_draw(0, y, UI_W, 8);
    lcd_cmd(0x29, NULL, 0);     /* display on */
    gpio_set_level(PIN_LCD_BL, 1);

    tp_select(true);
    tp_xfer(0x90);              /* arm the touch IRQ */
    tp_select(false);
    events = xQueueCreate(8, sizeof(hw_event_t));
    xTaskCreate(input_task, "input", 3072, NULL, 5, NULL);
}

/* --- time, storage, serial ------------------------------------------------- */
int64_t hw_us(void) { return esp_timer_get_time(); }
void hw_sleep_ms(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
unsigned hw_free_heap(void) { return (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT); }

bool hw_load(const char *key, void *data, size_t size) {
    nvs_handle_t h;
    if (nvs_open("tower", NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = size;
    bool ok = nvs_get_blob(h, key, data, &n) == ESP_OK && n == size;
    nvs_close(h);
    return ok;
}
void hw_save(const char *key, const void *data, size_t size) {
    nvs_handle_t h;
    if (nvs_open("tower", NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_blob(h, key, data, size) == ESP_OK) nvs_commit(h);
    nvs_close(h);
}

int hw_poll_line(char *line, size_t size) { return burst_serial_poll_line(line, size); }
size_t hw_try_send(const void *data, size_t size) { return burst_serial_try_send(data, size); }
