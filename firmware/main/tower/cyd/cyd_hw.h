/* Everything the CYD app needs from the board. The app and UI include only
 * this, so host/cyd_sim.c can run them unchanged on a PC. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(CYD_BOARD_50_RGB_S3)
#define UI_W 800
#define UI_H 480
#define HW_NATIVE_PIXELS 1      /* hw_buf is plain RGB565 */
#define HW_COLOR_OPTS 0         /* no controller to invert or swap colours */
#elif defined(CYD_BOARD_35_40_ST7796) || defined(CYD_BOARD_40_ST7796_S3)
#define UI_W 480
#define UI_H 320
#else
#define UI_W 320
#define UI_H 240
#endif

#ifndef HW_COLOR_OPTS
#define HW_NATIVE_PIXELS 0
#define HW_COLOR_OPTS 1
#endif
/* Resistive panels need calibrating; capacitive ones report screen pixels. */
#if defined(CYD_BOARD_40_ST7796_S3) || defined(CYD_BOARD_50_RGB_S3)
#define HW_TOUCH_CAL 0
#else
#define HW_TOUCH_CAL 1
#endif

#define HW_BUF_PX (UI_W * 8)
extern uint16_t *hw_buf;        /* pixels to send: RGB565, byte-swapped for SPI */

typedef enum { EV_NONE, EV_TAP, EV_HOLD, EV_TOUCH, EV_LONG } ev_type_t;
typedef struct {
    ev_type_t type;             /* EV_TAP, EV_HOLD, EV_LONG: the BOOT button */
    int16_t x, y;               /* EV_TOUCH: raw readings, or pixels (HW_TOUCH_CAL 0) */
} hw_event_t;

typedef struct {
    bool invert, swap_rb, rotate180;
} hw_panel_opts_t;

void hw_init(const hw_panel_opts_t *opts);
void hw_panel_opts(const hw_panel_opts_t *opts); /* apply at run time */
void hw_draw(int x, int y, int w, int h);        /* sends w*h pixels of hw_buf */
bool hw_event(hw_event_t *ev);                   /* false when none waiting */

/* The 5.0" display drowns weak signals while it is being sent. Captures wait
 * for the gap between frames unless this is turned off (to measure it). */
#if defined(CYD_BOARD_50_RGB_S3)
#define HW_QUIET 1
void hw_quiet(bool on);
#else
#define HW_QUIET 0
static inline void hw_quiet(bool on) { (void)on; }
#endif

int64_t hw_us(void);
void hw_sleep_ms(int ms);
unsigned hw_free_heap(void);

bool hw_load(const char *key, void *data, size_t size);
void hw_save(const char *key, const void *data, size_t size);

int hw_poll_line(char *line, size_t size);       /* 1 when a line arrived */
size_t hw_try_send(const void *data, size_t size);
