/* Tower Hunter: LTE sync detection on a 16 MS/s ESP32-C6 I/Q snapshot.
 *
 * Plain C with no ESP-IDF dependencies, so host/c_harness.c can run the exact
 * same code on a PC. host/lte_sync.py is the readable reference version.
 *
 * Pipeline for one snapshot (16380 samples, about 1 ms):
 *   th_decimate()   unpack 10-bit I/Q, mix the carrier centre to 0 Hz,
 *                   low-pass and decimate by 8 to 2 MS/s
 *   th_detect()     find the PSS (N_ID2, timing, frequency offset), then
 *                   decode the SSS next to it (N_ID1) -> PCI = 3*N_ID1 + N_ID2
 * The PSS repeats every 5 ms, so roughly one snapshot in five contains it.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define TH_FS_IN   16000000
#define TH_DEC     8
#define TH_FS      (TH_FS_IN / TH_DEC)   /* 2 MS/s */
#define TH_NSYM    133                   /* one 66.7 us OFDM symbol at 2 MS/s */
#define TH_MAX_OUT 2048

typedef struct {
    int16_t re, im;
} th_cs16;

typedef struct {
    int pci;          /* 0..503, or -1 if only the PSS was found */
    int nid1, nid2;
    int subframe;     /* 0 or 5 */
    int tdd;          /* 1 if the SSS spacing matched TDD */
    int pos;          /* PSS start, in 2 MS/s samples */
    float metric;     /* PSS match 0..1 (gain independent) */
    float sss_quality;/* SSS match 0..1 */
    float cfo_hz;     /* frequency offset of the cell vs. our tuning */
    float snr_db;     /* from the PSS channel estimate */
    float sync_db;    /* PSS power, dB relative to one ADC LSB^2 */
#ifdef TH_CYD
    int64_t time_us;  /* when this PSS began, by the board's clock */
#endif
} th_cell_t;

typedef struct {
    float power_db;   /* mean power of the 2 MS/s centre band, dB re 1 LSB^2 */
    float raw_db;     /* mean power of the whole 16 MHz snapshot */
    int peak;         /* largest |I| or |Q| in the snapshot (511 = clipping) */
} th_level_t;

void th_dsp_init(void);

/* The C6 writes (I, -Q) to the dump, and CAP20 preserves those bits.
 * Convert at the input boundary so positive frequency always means RF > LO. */
static inline int th_sx10(uint32_t v) { return (int)(v & 511u) - (int)(v & 512u); }
static inline int th_i(uint32_t word) { return th_sx10(word); }
#ifdef TH_CYD
extern bool th_iq_flip; /* Setup > Mirror the radio: undo the conversion */
static inline int th_q(uint32_t word) { int q = th_sx10(word >> 10); return th_iq_flip ? q : -q; }
#else
static inline int th_q(uint32_t word) { return -th_sx10(word >> 10); }
#endif

/* raw: packed words (I in bits 0-9, -Q in bits 10-19, both signed). It is
 * overwritten (used as scratch). Returns the number of output samples. */
int th_decimate(uint32_t *raw, int n, float shift_hz, th_cs16 *out, th_level_t *level);

/* Search one decimated snapshot. cfo_center/cfo_span bound the frequency
 * offsets tried (Hz). Returns true and fills *cell if a PSS was found. */
bool th_detect(const th_cs16 *y, int n, float cfo_center, float cfo_span, float threshold, th_cell_t *cell);
