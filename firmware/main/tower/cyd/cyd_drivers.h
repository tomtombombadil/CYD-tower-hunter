/* Between cyd_hw.c and the board's display and touch drivers. */
#pragma once
#include "cyd_hw.h"

void lcd_init(void);            /* leaves the backlight off */
void touch_init(void);          /* after lcd_init: they can share a bus */
/* One reading: raw values on resistive panels, screen pixels (before any
 * Turn screen 180) on capacitive ones. False when nothing is pressed. */
bool touch_read(int *x, int *y);
