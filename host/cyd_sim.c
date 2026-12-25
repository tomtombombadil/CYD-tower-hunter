/* The board side of the CYD app for a PC: a frame buffer, a clock, and radio
 * and input supplied by test_cyd_app.py. The app itself is unchanged. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cyd_hw.h"
#include "th_app.h"

typedef void (*fill_fn)(unsigned lo, unsigned count, uint32_t *raw);
typedef int (*input_fn)(int *x, int *y);        /* event type, or -1 to stop */
typedef void (*text_fn)(const char *s);

uint16_t sim_fb[UI_W * UI_H];
int sim_w = UI_W, sim_h = UI_H, sim_gain = -1, sim_bad_draws;
int sim_touch_cal = HW_TOUCH_CAL;
int64_t sim_us;
hw_panel_opts_t sim_panel;
static fill_fn fill;
static input_fn input;
static text_fn log_line;
static jmp_buf stop;
static char pending[160];

static uint16_t buf[HW_BUF_PX];
uint16_t *hw_buf = buf;

void hw_init(const hw_panel_opts_t *o) { sim_panel = *o; }
void hw_panel_opts(const hw_panel_opts_t *o) { sim_panel = *o; }
void hw_draw(int x, int y, int w, int h) {
    sim_us += 40 + (int64_t)w * h * 16 / 40;    /* 40 MHz SPI */
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > UI_W || y + h > UI_H || w * h > HW_BUF_PX) {
        sim_bad_draws++;
        return;
    }
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++) {
            uint16_t v = hw_buf[r * w + c];
            sim_fb[(y + r) * UI_W + x + c] = HW_NATIVE_PIXELS ? v : (uint16_t)(v >> 8 | v << 8);
        }
}
bool hw_event(hw_event_t *ev) {
    int x = 0, y = 0, t = input(&x, &y);
    if (t < 0) longjmp(stop, 1);
    if (!t) return false;
    *ev = (hw_event_t){(ev_type_t)t, (int16_t)x, (int16_t)y};
    return true;
}
#if HW_QUIET
void hw_quiet(bool on) { (void)on; }
#endif
int64_t hw_us(void) { return ++sim_us; }
void hw_sleep_ms(int ms) { sim_us += ms * 1000; }
unsigned hw_free_heap(void) { return 64 * 1024; }

static struct { char key[16]; unsigned char data[128]; size_t size; } store[8];
bool hw_load(const char *key, void *data, size_t size) {
    for (int i = 0; i < 8; i++)
        if (store[i].size == size && !strcmp(store[i].key, key)) { memcpy(data, store[i].data, size); return true; }
    return false;
}
void hw_save(const char *key, const void *data, size_t size) {
    int i = 0;
    while (store[i].size && strcmp(store[i].key, key)) i++;
    snprintf(store[i].key, sizeof(store[i].key), "%s", key);
    memcpy(store[i].data, data, size);
    store[i].size = size;
}
int hw_poll_line(char *line, size_t size) {
    if (!pending[0]) return 0;
    snprintf(line, size, "%s", pending);
    pending[0] = 0;
    return 1;
}
void sim_serial(const char *s) { snprintf(pending, sizeof(pending), "%s", s); }
size_t hw_try_send(const void *data, size_t size) {
    char s[256];
    snprintf(s, sizeof(s), "%.*s", (int)size, (const char *)data);
    log_line(s);
    return size;
}

static int64_t started;
static int aim = -1;
void th_radio_aim(int phase_us, bool must) { (void)must; aim = phase_us; }
bool th_radio_capture(unsigned lo, unsigned count, uint32_t **out) {
    static uint32_t raw[16384];
    if (aim >= 0) sim_us += ((aim - sim_us) % 5000 + 5000) % 5000;
    aim = -1;
    started = sim_us;
    fill(lo, count, raw);
    sim_us += count == 4096 ? 15130 : 90370;    /* roughly the board's pace */
    *out = raw;
    return true;
}
int64_t th_radio_time(void) { return started; }
void th_radio_set_gain(int gain) { sim_gain = gain; }
int th_radio_gain_max(void) { return 79; }
void th_radio_set_bandwidth(unsigned mhz) { (void)mhz; }

static void stock(char *line) { log_line("STOCK "); log_line(line); }

void sim_run(fill_fn f, input_fn i, text_fn t) {
    fill = f;
    input = i;
    log_line = t;
    if (!setjmp(stop)) tower_hunter_run(stock);
}
