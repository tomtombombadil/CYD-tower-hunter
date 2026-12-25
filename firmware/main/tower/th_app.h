#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Runs forever. Stock esp-sdr serial commands are handed to `stock` and pause
 * the app until "TH RESUME" or a button press. */
void tower_hunter_run(void (*stock)(char *line));

/* Radio API implemented in families/c5_c6_c61/receiver.c and
 * targets/esp32 and esp32s3/receiver.c. */
bool th_radio_capture(unsigned mhz, unsigned n, uint32_t **buf);
void th_radio_set_gain(int index); /* -1 = hardware AGC */
int th_radio_gain_max(void);
void th_radio_set_bandwidth(unsigned mhz);
