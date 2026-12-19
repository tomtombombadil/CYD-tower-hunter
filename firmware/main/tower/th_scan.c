#include "th_scan.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "th_app.h"

#define BIN_HZ 62500.0f         /* 256-point FFT at 16 MS/s */
#define NFFT 256
#define KEEP 80                 /* use bins -80..79: the central 10 MHz */
#define PANO_CAPTURE 4096
#define BURST 16380
#define DC_GUARD 6               /* bins either side of the LO leak (375 kHz) */
#define LO_OFFSET_MHZ 3          /* tune this far above a carrier so its sync
                                  * signals stay clear of the LO leak */
#define OCC_DB 3.0f              /* occupied: this far over the floor */

typedef struct {
    int start, end;             /* MHz, downlink */
    const char *name;
} band_t;

/* LTE downlink ranges the ESP32-C6 receiver reaches (about 1950-2850 MHz).
 * Names are the North American ones; B4/66 also covers Europe/Asia's B1
 * (2110-2170) and B41 overlaps B7 (2620-2690). */
static const band_t bands[] = {
    {1950, 1995, "B2/25"},
    {2110, 2200, "B4/66"},
    {2350, 2360, "B30"},
    {2496, 2690, "B41"},
};
#define NBANDS (int)(sizeof(bands) / sizeof(bands[0]))

const char *th_band_name(float mhz) {
    for (int b = 0; b < NBANDS; b++)
        if (mhz >= bands[b].start && mhz <= bands[b].end) return bands[b].name;
    return "?";
}

/* --- small fixed-point FFT ------------------------------------------- */
static int16_t tw_re[NFFT / 2], tw_im[NFFT / 2], hann[NFFT];
static bool fft_ready;
/* Big buffers live on the heap: on the C6, BSS must stay below the 256 KB the
 * radio's capture engine owns. */
static float *acc, *spec;
static int32_t *fre, *fim;
static int16_t *pano, *sorted;
static th_cs16 *ybuf;
#define PANO_BINS 5600

static void fft_init(void) {
    for (int i = 0; i < NFFT / 2; i++) {
        tw_re[i] = (int16_t)lrintf(16383 * cosf(2 * (float)M_PI * i / NFFT));
        tw_im[i] = (int16_t)lrintf(-16383 * sinf(2 * (float)M_PI * i / NFFT));
    }
    for (int i = 0; i < NFFT; i++) hann[i] = (int16_t)lrintf(32767 * 0.5f * (1 - cosf(2 * (float)M_PI * i / NFFT)));
    acc = malloc(sizeof(float) * NFFT);
    spec = malloc(sizeof(float) * 2 * KEEP);
    fre = malloc(sizeof(int32_t) * NFFT);
    fim = malloc(sizeof(int32_t) * NFFT);
    pano = malloc(sizeof(int16_t) * PANO_BINS);
    sorted = malloc(sizeof(int16_t) * PANO_BINS);
    ybuf = malloc(sizeof(th_cs16) * TH_MAX_OUT);
    fft_ready = true;
}

/* In place, int32 complex, scaled by 1/2 per stage (so by 1/NFFT overall). */
static void fft(int32_t *re, int32_t *im) {
    for (int i = 1, j = 0; i < NFFT; i++) {
        int bit = NFFT >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            int32_t t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= NFFT; len <<= 1) {
        int step = NFFT / len;
        for (int i = 0; i < NFFT; i += len)
            for (int k = 0; k < len / 2; k++) {
                int32_t wr = tw_re[k * step], wi = tw_im[k * step];
                int32_t *ar = &re[i + k], *ai = &im[i + k], *br = &re[i + k + len / 2], *bi = &im[i + k + len / 2];
                int32_t xr = (int32_t)(((int64_t)*br * wr - (int64_t)*bi * wi) >> 14);
                int32_t xi = (int32_t)(((int64_t)*br * wi + (int64_t)*bi * wr) >> 14);
                *br = (*ar - xr) >> 1;
                *bi = (*ai - xi) >> 1;
                *ar = (*ar + xr) >> 1;
                *ai = (*ai + xi) >> 1;
            }
    }
}

static inline int sx10(uint32_t v) { return (int)((int32_t)(v << 22) >> 22); }

/* Averaged power spectrum (dB) of one capture, for the central 2*KEEP bins. */
static bool spectrum(int lo_mhz, float *out_db, int *peak) {
    uint32_t *raw;
    if (!th_radio_capture((unsigned)lo_mhz, PANO_CAPTURE, &raw)) return false;
    int32_t *re = fre, *im = fim;
    memset(acc, 0, sizeof(float) * NFFT);
    int pk = 0;
    /* Remove the LO leak's DC offset before windowing so its skirt stays narrow. */
    int32_t mi = 0, mq = 0;
    for (int i = 0; i < PANO_CAPTURE; i++) {
        mi += sx10(raw[i]);
        mq += sx10(raw[i] >> 10);
    }
    mi /= PANO_CAPTURE;
    mq /= PANO_CAPTURE;
    for (int s = 0; s + NFFT <= PANO_CAPTURE; s += NFFT) {
        for (int i = 0; i < NFFT; i++) {
            int a = sx10(raw[s + i]), b = sx10(raw[s + i] >> 10);
            if (abs(a) > pk) pk = abs(a);
            if (abs(b) > pk) pk = abs(b);
            a -= mi;
            b -= mq;
            re[i] = (a * hann[i]) >> 6;  /* 511 * 32767 >> 6: fits with headroom */
            im[i] = (b * hann[i]) >> 6;
        }
        fft(re, im);
        for (int i = 0; i < NFFT; i++) acc[i] += (float)re[i] * re[i] + (float)im[i] * im[i];
    }
    for (int b = -KEEP; b < KEEP; b++) out_db[b + KEEP] = 10 * log10f(acc[(b + NFFT) % NFFT] + 1.0f);
    /* The LO leaks in at DC with a skirt a few hundred kHz wide, which the
     * first on-air test read as a row of narrow "carriers". Bridge bins
     * -DC_GUARD..DC_GUARD with a straight line between their neighbours. */
    float l = (out_db[KEEP - DC_GUARD - 2] + out_db[KEEP - DC_GUARD - 1]) / 2;
    float r = (out_db[KEEP + DC_GUARD + 1] + out_db[KEEP + DC_GUARD + 2]) / 2;
    for (int b = -DC_GUARD; b <= DC_GUARD; b++)
        out_db[KEEP + b] = l + (r - l) * (b + DC_GUARD + 1) / (2 * DC_GUARD + 2);
    *peak = pk;
    return true;
}

/* --- measurement of one carrier --------------------------------------- */
bool th_measure(float mhz, th_rx_state_t *rx, float cfo_span, th_level_t *level, th_cell_t *cell, bool *found) {
    if (!fft_ready) fft_init();
    th_cs16 *y = ybuf;
    int lo = (int)lroundf(mhz) + LO_OFFSET_MHZ;
    uint32_t *raw;
    *found = false;
    if (!th_radio_capture((unsigned)lo, BURST, &raw)) return false;
    int n = th_decimate(raw, BURST, (mhz - lo) * 1e6f, y, level);
    float cfo_center = rx->xtal_known ? mhz * rx->xtal_ppb * 1e-3f : 0;
    *found = th_detect(y, n, cfo_center, cfo_span, 0.25f, cell);
    return true;
}

/* --- the sweep --------------------------------------------------------- */
static int cmp_i16(const void *a, const void *b) {
    return *(const int16_t *)a - *(const int16_t *)b;
}

typedef struct {
    float mhz, width;
} guess_t;

int th_scan(th_rx_state_t *rx, th_carrier_t *carriers, th_scan_cb progress, th_cancel_cb cancel, void *ctx) {
    if (!fft_ready) fft_init();
    /* pano: dB x 10, 62.5 kHz bins, all bands */
    int band_off[NBANDS + 1];
    int total = 0, steps = 0;
    for (int b = 0; b < NBANDS; b++) {
        band_off[b] = total;
        total += (int)((bands[b].end - bands[b].start) * 1e6f / BIN_HZ);
        steps += (bands[b].end - bands[b].start + 9) / 10;
    }
    band_off[NBANDS] = total;
    th_scan_progress_t pr = {.steps = steps, .phase = "sweep"};

    /* Sweep at one fixed gain so the panorama is consistent; back off if
     * anything clips (a tower next door can). */
    for (int attempt = 0; attempt < 5; attempt++) {
        bool clipped = false;
        int maxpeak = 0;
        pr.step = 0;
        th_radio_set_gain(rx->gain);
        for (int b = 0; b < NBANDS && !clipped; b++) {
            for (int lo = bands[b].start + 5; lo - 5 < bands[b].end; lo += 10) {
                if (cancel && cancel(ctx)) return 0;
                pr.mhz = (float)lo;
                if (progress) progress(&pr, ctx);
                pr.step++;
                int peak;
                if (!spectrum(lo, spec, &peak)) continue;
                if (peak > maxpeak) maxpeak = peak;
                if (peak >= 500) { clipped = true; break; }
                for (int i = 0; i < 2 * KEEP; i++) {
                    float f = lo * 1e6f + (i - KEEP) * BIN_HZ;
                    int idx = (int)floorf((f - bands[b].start * 1e6f) / BIN_HZ);
                    if (idx >= 0 && band_off[b] + idx < band_off[b + 1]) pano[band_off[b] + idx] = (int16_t)(spec[i] * 10);
                }
            }
        }
        if (clipped && rx->gain > 8) { rx->gain -= 8; continue; }
        if (!clipped && maxpeak < 40 && rx->gain + 8 <= th_radio_gain_max()) { rx->gain += 8; continue; }
        break;
    }

    /* Noise floor: the panorama's 5th percentile (guard bands between carriers). */
    memcpy(sorted, pano, total * sizeof(int16_t));
    qsort(sorted, total, sizeof(int16_t), cmp_i16);
    float floor = sorted[total / 20] / 10.0f;

    /* Occupied runs, 5-bin smoothed, more than OCC_DB over the floor. */
    guess_t guess[24];
    int ng = 0;
    int quiet_idx = 0;
    float quiet_db = 1e9f;
    static const float std_w[] = {4.5f, 9.0f, 13.5f, 18.0f};
    for (int b = 0; b < NBANDS; b++) {
        int run0 = -1, gap = 0;
        for (int i = band_off[b]; i <= band_off[b + 1]; i++) {
            float s = 0;
            int c = 0;
            for (int k = i - 2; k <= i + 2; k++)
                if (k >= band_off[b] && k < band_off[b + 1]) { s += pano[k] / 10.0f; c++; }
            s = c ? s / c : floor;
            if (i < band_off[b + 1] && s < quiet_db && i - band_off[b] > 12 && band_off[b + 1] - i > 12) {
                quiet_db = s;
                quiet_idx = i;
            }
            bool occ = i < band_off[b + 1] && s > floor + OCC_DB;
            if (occ) {
                if (run0 < 0) run0 = i;
                gap = 0;
            } else if (run0 >= 0 && (++gap > 3 || i == band_off[b + 1])) {
                int run1 = i - gap;
                float w = (run1 - run0 + 1) * BIN_HZ / 1e6f;
                float lo_mhz = bands[b].start + (run0 - band_off[b]) * BIN_HZ / 1e6f;
                float hi_mhz = lo_mhz + w;
                run0 = -1;
                if (w < 3.5f) continue;
                bool single = false;
                for (int k = 0; k < 4; k++)
                    if (fabsf(w - std_w[k]) < 1.2f) single = true;
                if (single && ng < 24) guess[ng++] = (guess_t){(lo_mhz + hi_mhz) / 2, w};
                else
                    for (int k = 0; k < 4 && ng < 22; k++)
                        if (std_w[k] < w) {
                            guess[ng++] = (guess_t){lo_mhz + std_w[k] / 2, std_w[k]};
                            guess[ng++] = (guess_t){hi_mhz - std_w[k] / 2, std_w[k]};
                        }
            }
        }
    }

    /* Noise reference for levels: the quietest spot, through the same
     * decimating path the carriers are measured with. */
    float quiet_mhz = 0;
    for (int b = 0; b < NBANDS; b++)
        if (quiet_idx >= band_off[b] && quiet_idx < band_off[b + 1])
            quiet_mhz = bands[b].start + (quiet_idx - band_off[b]) * BIN_HZ / 1e6f;
    rx->floor_db = 0;
    for (int k = 0; k < 3; k++) {
        th_level_t lv;
        th_cell_t c;
        bool f;
        if (th_measure(quiet_mhz, rx, 0, &lv, &c, &f)) rx->floor_db += lv.power_db / 3;
    }

    /* Confirm each guess by decoding its sync signals. */
    int nc = 0;
    pr.phase = "verify";
    pr.steps = ng;
    for (int g = 0; g < ng; g++) {
        float mhz = roundf(guess[g].mhz * 10) / 10;
        bool dup = false;
        for (int c = 0; c < nc; c++)
            if (fabsf(carriers[c].mhz - mhz) < 1.0f) dup = true;
        if (dup) continue;
        pr.step = g;
        pr.mhz = mhz;
        pr.found = nc;
        th_carrier_t car = {.mhz = mhz, .width_mhz = guess[g].width, .pci = -1};
        int pcis[8], npcis = 0, decodes = 0;
        float best = 0, power = 0;
        int powers = 0;
        bool any = false;
        for (int burst = 0; burst < 14 && decodes < 3; burst++) {
            if (cancel && cancel(ctx)) return nc;
            if (progress) progress(&pr, ctx);
            th_level_t lv;
            th_cell_t cell;
            bool found;
            float span = rx->xtal_known ? 120e3f : 140e3f;
            if (!th_measure(car.mhz, rx, span, &lv, &cell, &found)) continue;
            power += lv.power_db;
            powers++;
            if (!found) continue;
            /* Our guess can be off by whole 100 kHz raster steps; the crystal
             * error is the remainder. Learn it from the first good cell. */
            float xtal_hz = rx->xtal_known ? car.mhz * rx->xtal_ppb * 1e-3f : 0;
            float steps100 = roundf((cell.cfo_hz - xtal_hz) / 100e3f);
            if (!rx->xtal_known && cell.pci >= 0 && cell.sss_quality > 0.5f) {
                rx->xtal_ppb = (cell.cfo_hz - steps100 * 100e3f) / (car.mhz + steps100 * 0.1f) * 1e3f;
                rx->xtal_known = true;
            }
            if (steps100 != 0) car.mhz += steps100 * 0.1f;
            any = true;
            if (cell.pci >= 0 && cell.sss_quality > 0.5f) {
                decodes++;
                bool seen = false;
                for (int k = 0; k < npcis; k++) seen |= pcis[k] == cell.pci;
                if (!seen && npcis < 8) pcis[npcis++] = cell.pci;
            }
            if (cell.metric > best) {
                best = cell.metric;
                if (cell.pci >= 0 && cell.sss_quality > 0.5f) car.pci = cell.pci;
                car.tdd = cell.tdd;
                car.snr_db = cell.snr_db;
            }
        }
        if (!any) continue;
        car.pcis_seen = npcis;
        car.band = th_band_name(car.mhz);
        car.level_db = (powers ? power / powers : 0) - rx->floor_db;
        bool dup2 = false;
        for (int c = 0; c < nc; c++)
            if (fabsf(carriers[c].mhz - car.mhz) < 0.15f) dup2 = true;
        if (!dup2 && nc < TH_MAX_CARRIERS) carriers[nc++] = car;
    }
    /* Strongest first. */
    for (int i = 1; i < nc; i++)
        for (int j = i; j > 0 && carriers[j].level_db > carriers[j - 1].level_db; j--) {
            th_carrier_t t = carriers[j];
            carriers[j] = carriers[j - 1];
            carriers[j - 1] = t;
        }
    return nc;
}
