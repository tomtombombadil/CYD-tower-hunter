/* Everything the CYD app needs from the board. The app and UI include only
 * this, so host/cyd_sim.c can run them unchanged on a PC. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(CYD_BOARD_35_40_ST7796)
#define UI_W 480
#define UI_H 320
#else
#define UI_W 320
#define UI_H 240
#endif

#define HW_BUF_PX (UI_W * 8)
extern uint16_t *hw_buf;        /* pixels to send: RGB565, byte-swapped */

typedef enum { EV_NONE, EV_TAP, EV_HOLD, EV_TOUCH } ev_type_t;
typedef struct {
    ev_type_t type;             /* EV_TAP and EV_HOLD are the BOOT button */
    int16_t x, y;               /* EV_TOUCH: raw 12-bit touch readings */
} hw_event_t;

typedef struct {
    bool invert, swap_rb, rotate180;
} hw_panel_opts_t;

void hw_init(const hw_panel_opts_t *opts);
void hw_panel_opts(const hw_panel_opts_t *opts); /* apply at run time */
void hw_draw(int x, int y, int w, int h);        /* sends w*h pixels of hw_buf */
bool hw_event(hw_event_t *ev);                   /* false when none waiting */

int64_t hw_us(void);
void hw_sleep_ms(int ms);
unsigned hw_free_heap(void);

bool hw_load(const char *key, void *data, size_t size);
void hw_save(const char *key, const void *data, size_t size);

int hw_poll_line(char *line, size_t size);       /* 1 when a line arrived */
size_t hw_try_send(const void *data, size_t size);
