/* The touch chips: XPT2046 (resistive, on its own pins or the display's bus),
 * FT6336 and GT911 (capacitive, I2C). */
#include "cyd_board.h"
#include "cyd_drivers.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#if defined(TOUCH_XPT2046_SOFT) || defined(TOUCH_XPT2046_SHARED)
#ifdef TOUCH_XPT2046_SHARED
#include "driver/spi_master.h"
#endif

#if defined(TOUCH_XPT2046_SOFT)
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
static void tp_bus_init(void) {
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
static void tp_bus_init(void) {
    /* 1 MHz: the larger panels need the settling time. */
    spi_device_interface_config_t dev = {.clock_speed_hz = 1000 * 1000, .mode = 0, .spics_io_num = PIN_TP_CS,
                                         .queue_size = 1};
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dev, &tp));
}
#endif

static int median(int *v, int n) {
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && v[j] < v[j - 1]; j--) { int t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
    return v[n / 2];
}

bool touch_read(int *x, int *y) {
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

void touch_init(void) {
    gpio_config_t in = {.pin_bit_mask = 1ULL << PIN_TP_IRQ, .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
    tp_bus_init();
    tp_select(true);
    tp_xfer(0x90);              /* arm the touch IRQ */
    tp_select(false);
}

#else /* I2C */
#include "driver/i2c_master.h"

static i2c_master_dev_handle_t tp;

static bool tp_get(const uint8_t *reg, size_t nreg, uint8_t *out, size_t n) {
    return tp && i2c_master_transmit_receive(tp, reg, nreg, out, n, 20) == ESP_OK;
}
static void tp_reset(int low_ms, int wait_ms) {
    gpio_config_t out = {.pin_bit_mask = 1ULL << PIN_TP_RST, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
    gpio_set_level(PIN_TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(low_ms));
    gpio_set_level(PIN_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(wait_ms));
}
/* Finds the chip at one of its addresses; without it the BOOT button is left. */
static void tp_attach(const uint8_t *addr, int count) {
    i2c_master_bus_config_t bus = {.i2c_port = 0, .sda_io_num = PIN_TP_SDA, .scl_io_num = PIN_TP_SCL,
                                   .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
                                   .flags = {.enable_internal_pullup = 1}};
    i2c_master_bus_handle_t handle;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus, &handle));
    for (int tries = 0; tries < 20 && !tp; tries++) {
        for (int i = 0; i < count && !tp; i++) {
            if (i2c_master_probe(handle, addr[i], 20) != ESP_OK) continue;
            i2c_device_config_t dev = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr[i],
                                       .scl_speed_hz = 400000};
            ESP_ERROR_CHECK(i2c_master_bus_add_device(handle, &dev, &tp));
        }
        if (!tp) vTaskDelay(pdMS_TO_TICKS(20));
    }
}

#ifdef TOUCH_FT6336
void touch_init(void) {
    tp_reset(10, 200);
    tp_attach((const uint8_t[]){0x38}, 1);
}
bool touch_read(int *x, int *y) {
    /* Stay in the active mode: the monitor mode misses the first tap. */
    static bool active;
    if (tp && !active) active = i2c_master_transmit(tp, (const uint8_t[]){0x86, 0x00}, 2, 20) == ESP_OK;
    uint8_t d[5];
    if (!tp_get((const uint8_t[]){0x02}, 1, d, sizeof(d))) return false;
    int points = d[0] & 15;
    if (points < 1 || points > 2) return false;
    int px = (d[1] & 15) << 8 | d[2], py = (d[3] & 15) << 8 | d[4];
    *x = py;                    /* the chip reports the panel upright, 320x480 */
    *y = UI_H - 1 - px;
    return true;
}
#else /* TOUCH_GT911 */
void touch_init(void) {
    /* INT low through the reset: address 0x5D and the chip's own timing. */
    gpio_config_t irq = {.pin_bit_mask = 1ULL << PIN_TP_IRQ, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&irq);
    gpio_set_level(PIN_TP_IRQ, 0);
    tp_reset(11, 56);
    irq.mode = GPIO_MODE_INPUT;
    gpio_config(&irq);
    vTaskDelay(pdMS_TO_TICKS(50));
    tp_attach((const uint8_t[]){0x5D, 0x14}, 2);
}
bool touch_read(int *x, int *y) {
    static bool down;
    static int px, py;
    uint8_t st, d[4];
    if (!tp_get((const uint8_t[]){0x81, 0x4E}, 2, &st, 1)) return down = false;
    if (st & 0x80) {            /* a new report; otherwise nothing changed */
        down = (st & 15) > 0 && tp_get((const uint8_t[]){0x81, 0x50}, 2, d, 4);
        if (down) {
            px = d[0] | d[1] << 8;
            py = d[2] | d[3] << 8;
        }
        (void)i2c_master_transmit(tp, (const uint8_t[]){0x81, 0x4E, 0}, 3, 20);
    }
    *x = PANEL_TURNED ? UI_W - 1 - px : px;
    *y = PANEL_TURNED ? UI_H - 1 - py : py;
    return down;
}
#endif
#endif
