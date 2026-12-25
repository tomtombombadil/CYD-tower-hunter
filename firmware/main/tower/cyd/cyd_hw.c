/* Input events, storage, time and serial for the CYD boards (cyd_board.h). */
#include "cyd_drivers.h"

#include <stdlib.h>
#include <string.h>

#include "burst_serial.h"
#include "cyd_board.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

#define HOLD_MS 700
#define LONG_MS 5000

uint16_t *hw_buf;
static QueueHandle_t events;

/* One event per press: a touch after two good readings, a BOOT tap on
 * release, a BOOT hold after HOLD_MS, a long one after LONG_MS. */
static void input_task(void *arg) {
    (void)arg;
    int64_t down = 0;
    bool held = false, very = false, touched = false;
    int good = 0, bad = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(HW_TOUCH_CAL ? 10 : 20));
        int64_t now = esp_timer_get_time() / 1000;
        bool pressed = gpio_get_level(PIN_BOOT) == 0;
        if (pressed && !down) { down = now; held = very = false; }
        if (pressed && !held && now - down >= HOLD_MS) {
            xQueueSend(events, (&(hw_event_t){.type = EV_HOLD}), 0);
            held = true;
        }
        if (pressed && !very && now - down >= LONG_MS) {
            xQueueSend(events, (&(hw_event_t){.type = EV_LONG}), 0);
            very = true;
        }
        if (!pressed && down) {
            if (!held && now - down >= 30) xQueueSend(events, (&(hw_event_t){.type = EV_TAP}), 0);
            down = 0;
        }
        int x, y;
        if (touch_read(&x, &y)) {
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
static void output(int pin, int level) {
    if (pin < 0) return;
    gpio_set_level(pin, level);
    gpio_config_t out = {.pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
    gpio_set_level(pin, level);
}

void hw_init(const hw_panel_opts_t *opts) {
    output(PIN_LCD_BL, 0);      /* dark until the first screen is drawn */
    output(PIN_LED_OR_AMP, 1);
    output(PIN_SPEAKER, 0);
#ifdef PIN_TP_CS
    output(PIN_TP_CS, 1);
#endif
    gpio_config_t boot = {.pin_bit_mask = 1ULL << PIN_BOOT, .mode = GPIO_MODE_INPUT, .pull_up_en = 1};
    gpio_config(&boot);
    lcd_init();
    hw_panel_opts(opts);
    memset(hw_buf, 0, HW_BUF_PX * 2);
    for (int y = 0; y < UI_H; y += 8) hw_draw(0, y, UI_W, 8);
    touch_init();
    gpio_set_level(PIN_LCD_BL, 1);
    events = xQueueCreate(8, sizeof(hw_event_t));
    xTaskCreatePinnedToCore(input_task, "input", 3072, NULL, 5, NULL, 0);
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
