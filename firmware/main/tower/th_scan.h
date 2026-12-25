/* Band sweep: find LTE carriers in a spectrum panorama, then confirm each one
 * by decoding its sync signals. */
#pragma once
#include <stdbool.h>

#include "th_dsp.h"

#ifdef TH_CYD
#define TH_MAX_CARRIERS 32
#else
#define TH_MAX_CARRIERS 12
#endif
#define TH_QUIET 7          /* places where the noise is measured */

typedef struct {
    float mhz;          /* carrier centre (corrected to the 100 kHz raster) */
    float width_mhz;    /* occupied width seen in the panorama */
    const char *band;
    int pci;            /* confirmed PCI, -1 for a manual tune */
    int pcis_seen;      /* distinct PCIs heard on this carrier */
    bool tdd;
    float level_db;     /* dB above the noise floor, at scan time */
    float snr_db;
} th_carrier_t;

typedef struct {
    float mhz;          /* current LO, for the progress display */
    int step, steps;
    int found;
    const char *phase;  /* "sweep" or "verify" */
} th_scan_progress_t;

typedef void (*th_scan_cb)(const th_scan_progress_t *p, void *ctx);
typedef bool (*th_cancel_cb)(void *ctx);

typedef struct {
    int gain;           /* manual gain index used for the scan */
    float floor_db;     /* decimated-band noise power at that gain */
    float xtal_ppb;     /* crystal error learned from the first cell */
    bool xtal_known;
#ifdef TH_CYD
    float floors[TH_QUIET]; /* noise power at each quiet place, at that gain */
#endif
} th_rx_state_t;

/* One burst on `mhz` (carrier centre, any 100 kHz step): capture, decimate,
 * detect. Returns false if the capture failed. *found tells whether a cell
 * was decoded into *cell. Pass NULL for cell to measure power only. */
bool th_measure(float mhz, th_rx_state_t *rx, float cfo_span, th_level_t *level, th_cell_t *cell, bool *found);

/* Sweep the bands, fill carriers (strongest first), return how many. */
#ifdef TH_CYD
/* Carriers to check first, and longest: the last scan's. */
void th_scan_known(const th_carrier_t *list, int count);
float th_floor(const th_rx_state_t *rx, float mhz); /* the noise near mhz */
/* Aim the next capture at a cell seen before. */
void th_aim_at(const th_cell_t *cell);
bool th_same_cell(const th_cell_t *a, const th_cell_t *b, float mhz);
extern bool th_scan_swept;  /* the last scan got past the sweep: rx is new */
extern unsigned th_captures, th_capture_errors; /* since the last scan began */
/* th_measure with the full crystal search, whatever is known already. */
bool th_measure_wide(float mhz, th_rx_state_t *rx, th_level_t *level, th_cell_t *cell, bool *found);
#endif
int th_scan(th_rx_state_t *rx, th_carrier_t *carriers, th_scan_cb progress, th_cancel_cb cancel, void *ctx);

const char *th_band_name(float mhz);

/* The last sweep's spectrum, for drawing: one entry per band. */
typedef struct {
    const char *name;
    int start_mhz, end_mhz;
    const int16_t *db10;    /* dB x 10 per 62.5 kHz bin; INT16_MIN: not swept */
    int bins;
} th_pano_t;
int th_pano_bands(void);
bool th_pano(int band, th_pano_t *out); /* false before the first sweep */
