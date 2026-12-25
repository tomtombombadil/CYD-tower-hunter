#include "th_scan.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "th_app.h"

#define BINS_PER_MHZ 16          /* 256-point FFT at 16 MS/s */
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

/* US LTE downlink ranges to try. The lower edge of PCS varies by board.
 * Names are the North American ones; B4/66 also covers Europe/Asia's B1
 * (2110-2170) and B41 overlaps B7 (2620-2690). */
static const band_t bands[] = {
    {2110, 2200, "B4/66"},
    {1930, 1995, "B2/25"},
    {2350, 2360, "B30"},
    {2496, 2690, "B41"},
};
#define NBANDS (int)(sizeof(bands) / sizeof(bands[0]))

const char *th_band_name(float mhz) {
    for (int b = 0; b < NBANDS; b++)
        if (mhz >= bands[b].start && mhz <= bands[b].end) return bands[b].name;
    return "?";
}

#ifdef TH_CYD
unsigned th_captures, th_capture_errors;
static bool capture_counted(unsigned mhz, unsigned n, uint32_t **raw) {
    bool ok = th_radio_capture(mhz, n, raw);
    th_captures++;
    th_capture_errors += !ok;
    return ok;
}
#define th_radio_capture capture_counted
#endif

/* --- small fixed-point FFT ------------------------------------------- */
static int16_t tw_re[NFFT / 2], tw_im[NFFT / 2], hann[NFFT];
static bool fft_ready;
/* Big buffers live on the heap: on the C6, BSS must stay below the 256 KB the
 * radio's capture engine owns. */
static float *acc, *spec;
static int32_t *fre, *fim;
static int16_t *pano, *sorted;
static th_cs16 *ybuf;
#define PANO_BINS (360 * BINS_PER_MHZ)
#ifdef TH_CYD
#define MAX_GUESSES 40
#else
#define MAX_GUESSES 24
#endif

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
        mi += th_i(raw[i]);
        mq += th_q(raw[i]);
    }
    mi /= PANO_CAPTURE;
    mq /= PANO_CAPTURE;
    for (int s = 0; s + NFFT <= PANO_CAPTURE; s += NFFT) {
        for (int i = 0; i < NFFT; i++) {
            int a = th_i(raw[s + i]), b = th_q(raw[s + i]);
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
    /* A weak pair can still be identified by repetition. Never expose a
     * PSS-only hit or an implausible offset as a decoded cell. */
    if (cell) {
        float span = rx->xtal_known ? cfo_span : 45000;
        *found = th_detect(y, n, cfo_center, span, 0.20f, cell)
                 && cell->pci >= 0 && cell->metric >= 0.19f && cell->sss_quality >= 0.32f
                 && fabsf(cell->cfo_hz - cfo_center) <= (rx->xtal_known ? 8500 : 45000)
                 && (mhz >= 2496 || !cell->tdd);
#ifdef TH_CYD
        cell->time_us = th_radio_time() + cell->pos / 2;    /* 2 MS/s */
#endif
    }
    return true;
}

/* --- the sweep --------------------------------------------------------- */
static int cmp_i16(const void *a, const void *b) {
    return *(const int16_t *)a - *(const int16_t *)b;
}

typedef struct {
    float mhz, width, score;
} guess_t;

/* Keep the best candidates across bands. Adjacent occupied channels can
 * look like one very wide block, so do not let it consume every slot. */
static void propose(guess_t *list, int *count, float centre, float width, float score) {
    centre = roundf(centre * 10) / 10;
    int i = 0;
    while (i < *count && fabsf(list[i].mhz - centre) > 0.05f) i++;
    if (i < *count && list[i].score >= score) return;
    if (i == *count) {
        if (i < MAX_GUESSES) (*count)++;
        else {
            i--;
            if (score <= list[i].score) return;
        }
    }
    while (i > 0 && score > list[i - 1].score) {
        list[i] = list[i - 1];
        i--;
    }
    list[i] = (guess_t){centre, width, score};
}

#ifdef TH_CYD
bool th_measure_wide(float mhz, th_rx_state_t *rx, th_level_t *level, th_cell_t *cell, bool *found) {
    th_rx_state_t open = *rx;
    open.xtal_known = false;
    return th_measure(mhz, &open, 0, level, cell, found);
}

/* Where to hear nothing but the receiver's own noise: gaps in the US
 * allocations. The front end's gain changes over the range (it falls towards
 * 1900 MHz, and steps at 2210 where the local oscillator's divider changes),
 * so the noise at a carrier is read off between the points either side. */
static const int16_t quiet[TH_QUIET][3] = {
    {1913, 1917, 1922}, {1997, 2005, 2015}, {2035, 2060, 2085}, {2203, 2205, 2206},
    {2225, 2245, 2265}, {2372, 2380, 2388}, {2695, 2700, 2705},
};
#define QUIET_AWS 2     /* the point the gain is chosen at */
#define QUIET_SPLIT 4   /* the first point above 2210 MHz */
bool th_scan_swept;

/* The lowest of several readings, so a burst in some of them doesn't count. */
static float quietest(th_rx_state_t *rx, float mhz, float best) {
    for (int k = 0; k < 3; k++) {
        th_level_t lv;
        bool f;
        if (th_measure(mhz, rx, 0, &lv, NULL, &f) && lv.power_db < best) best = lv.power_db;
    }
    return best;
}

/* Chips and boards need different gain for the same result. Pick the index
 * that puts the receiver's own noise at a fixed, small level: clear of the
 * converter's rounding (about -12 dB here), with the most room above it. */
#define NOISE_DB 0.0f
static void choose_gain(th_rx_state_t *rx) {
    int max = th_radio_gain_max();
    if (max < 20) return;
    for (int round = 0; round < 8; round++) {
        th_radio_set_gain(rx->gain);
        float noise = 1e9f;
        for (int i = 0; i < 3; i++) noise = quietest(rx, quiet[QUIET_AWS][i], noise);
        if (noise > 1e8f) return;       /* no captures at all */
        float off = NOISE_DB - noise;
        if (fabsf(off) <= 1.5f) return;
        int step = (int)lroundf(off > 10 ? 10 : off < -10 ? -10 : off), gain = rx->gain + step;
        gain = gain < 10 ? 10 : gain > max ? max : gain;
        if (gain == rx->gain) return;
        rx->gain = gain;
    }
}

static void measure_floors(th_rx_state_t *rx) {
    th_radio_set_gain(rx->gain);
    for (int q = 0; q < TH_QUIET; q++) {
        float noise = 1e9f;
        for (int i = 0; i < 3; i++) noise = quietest(rx, quiet[q][i], noise);
        rx->floors[q] = noise < 1e8f ? noise : 0;
    }
    rx->floor_db = rx->floors[QUIET_AWS];
}

float th_floor(const th_rx_state_t *rx, float mhz) {
    int lo = mhz < 2210 ? 0 : QUIET_SPLIT, hi = mhz < 2210 ? QUIET_SPLIT - 1 : TH_QUIET - 1;
    while (lo < hi && mhz > quiet[lo + 1][1]) lo++;
    if (lo == hi || mhz <= quiet[lo][1]) return rx->floors[lo];
    float at = (mhz - quiet[lo][1]) / (quiet[lo + 1][1] - quiet[lo][1]);
    return rx->floors[lo] + at * (rx->floors[lo + 1] - rx->floors[lo]);
}

void th_aim_at(const th_cell_t *cell) {
    /* The PSS in the middle; the SSS it needs comes up to 0.22 ms before it. */
    th_radio_aim((int)((cell->time_us - 520 + 5000) % 5000), true);
}

/* Two sightings of one cell: the same ID and frequency, and sync signals a
 * whole number of 5 ms periods apart. The last is what a chance match among
 * 504 IDs can't fake. Both clocks count: ours runs off by the crystal's error,
 * which is also what shifts the cell's frequency. */
bool th_same_cell(const th_cell_t *a, const th_cell_t *b, float mhz) {
    if (a->pci != b->pci || a->tdd != b->tdd || fabsf(a->cfo_hz - b->cfo_hz) > 5500) return false;
    if (a->sss_quality < 0.40f && b->sss_quality < 0.40f) return false;
    double apart = (double)(b->time_us - a->time_us) * (1 + (a->cfo_hz + b->cfo_hz) / 2 / (mhz * 1e6));
    double off = fabs(remainder(apart, a->subframe == b->subframe ? 10000 : 5000));
    if (a->subframe != b->subframe && fabs(remainder(apart, 10000)) < 2500) return false;
    return off < 12 + fabs(apart) * 3e-6;
}

static th_carrier_t known[TH_MAX_CARRIERS];
static int nknown;
void th_scan_known(const th_carrier_t *list, int count) {
    nknown = count > TH_MAX_CARRIERS ? TH_MAX_CARRIERS : count;
    memcpy(known, list, sizeof(*list) * nknown);
}

/* Listens to one carrier for up to `tries` snapshots. 1: confirmed (two that
 * agree), 0: nothing, -1: cancelled. fresh: the crystal was measured in this
 * scan; until then every other snapshot searches the full range, because the
 * saved value may be from a colder board, or wrong. */
static int confirm(th_rx_state_t *rx, th_carrier_t *car, int tries, bool fresh, th_cancel_cb cancel, void *ctx) {
    th_cell_t seen[12];
    int nseen = 0, since = 0, powers = 0, gain = rx->gain;
    float power = 0;
    int result = 0;
    for (int burst = 0; burst < (nseen ? tries + 28 : tries) && !result; burst++) {
        if (cancel && cancel(ctx)) { result = -1; break; }
        th_level_t lv;
        th_cell_t cell;
        bool found, wide = !fresh && (burst & 1);
        /* Step through the 5 ms so that every seven snapshots catch the sync
         * signals once; after a sighting, mostly listen where the next is due. */
        if (nseen && (since++ & 4) == 0) th_aim_at(&seen[(nseen - 1) % 12]);
        else th_radio_aim(burst * 800 % 5000, false);
        if (!(wide ? th_measure_wide(car->mhz, rx, &lv, &cell, &found)
                   : th_measure(car->mhz, rx, 0, &lv, &cell, &found))) continue;
        if (gain == rx->gain && powers < 3) {   /* levels: at the floor's gain only */
            power += lv.power_db;
            powers++;
        }
        /* One strong band sets the sweep's gain. Give this carrier its own. */
        if (powers >= 3) {
            int want = lv.peak >= 480 ? gain - 6 : lv.peak < 60 ? gain + 6 : gain;
            if (want != gain && want >= 0 && want <= th_radio_gain_max()) th_radio_set_gain(gain = want);
        }
        if (!found) continue;
        int same = 0;               /* four of one ID will do without the timing */
        for (int k = 0; k < nseen && k < 12; k++) same += seen[k].pci == cell.pci;
        for (int k = 0; k < nseen && k < 12; k++) {
            if (!th_same_cell(&seen[k], &cell, car->mhz) && !(same >= 3 && seen[k].pci == cell.pci)) continue;
            car->pci = cell.pci;
            car->pcis_seen = 1;
            car->tdd = cell.tdd;
            car->snr_db = cell.snr_db;
            rx->xtal_ppb = (cell.cfo_hz + seen[k].cfo_hz) * 500.0f / car->mhz;
            rx->xtal_known = true;
            result = 1;
            break;
        }
        seen[nseen++ % 12] = cell;
        since = 0;
    }
    if (gain != rx->gain) th_radio_set_gain(rx->gain);
    car->level_db = (powers ? power / powers : 0) - th_floor(rx, car->mhz);
    return result;
}

static int verify(th_rx_state_t *rx, const guess_t *guess, int ng, th_carrier_t *carriers, th_scan_cb progress,
                  th_cancel_cb cancel, void *ctx) {
    struct { float mhz, width; bool known, failed; } todo[TH_MAX_CARRIERS + MAX_GUESSES];
    int n = 0, nc = 0, first = 0;
    for (int i = 0; i < nknown; i++) {
        todo[n].mhz = known[i].mhz;
        todo[n].width = known[i].width_mhz;
        todo[n].known = true;
        todo[n++].failed = false;
    }
    for (int i = 0; i < ng; i++) {
        float mhz = roundf(guess[i].mhz * 10) / 10;
        bool dup = false;
        for (int k = 0; k < nknown; k++) dup |= fabsf(known[k].mhz - mhz) < 0.05f;
        if (dup) continue;
        todo[n].mhz = mhz;
        todo[n].width = guess[i].width;
        todo[n].known = todo[n].failed = false;
        n++;
    }
    bool fresh = false;
    th_scan_progress_t pr = {.phase = "verify", .steps = n};
    /* The first cell pins down the crystal, which makes weak ones easier to
     * hear: then go back once over those that failed before it. */
    for (int pass = 0; pass < 2; pass++) {
        int end = pass ? first : n;
        for (int i = 0; i < end && nc < TH_MAX_CARRIERS; i++) {
            if (pass && !todo[i].failed) continue;
            bool dup = false;
            for (int c = 0; c < nc; c++) dup |= fabsf(carriers[c].mhz - todo[i].mhz) < 1.0f;
            if (dup) continue;
            pr.step = pass ? n - 1 : i;
            pr.mhz = todo[i].mhz;
            pr.found = nc;
            if (progress) progress(&pr, ctx);
            th_carrier_t car = {.mhz = todo[i].mhz, .width_mhz = todo[i].width, .pci = -1,
                                .band = th_band_name(todo[i].mhz)};
            int r = confirm(rx, &car, todo[i].known ? 48 : 24, fresh, cancel, ctx);
            if (r < 0) return nc;
            todo[i].failed = !r;
            if (!r) continue;
            carriers[nc++] = car;
            if (!fresh) first = i;
            fresh = true;
        }
        if (!fresh) break;
    }
    return nc;
}
#endif

int th_scan(th_rx_state_t *rx, th_carrier_t *carriers, th_scan_cb progress, th_cancel_cb cancel, void *ctx) {
    if (!fft_ready) fft_init();
    /* pano: dB x 10, 62.5 kHz bins, all bands */
    int band_off[NBANDS + 1];
    int total = 0, steps = 0;
    for (int b = 0; b < NBANDS; b++) {
        band_off[b] = total;
        total += (bands[b].end - bands[b].start) * BINS_PER_MHZ;
        steps += (bands[b].end - bands[b].start + 9) / 10;
    }
    if (total > PANO_BINS) return 0;
    band_off[NBANDS] = total;
    th_scan_progress_t pr = {.steps = steps, .phase = "sweep"};

#ifdef TH_CYD
    th_scan_swept = false;
    choose_gain(rx);
#endif
    /* Sweep at one fixed gain so the panorama is consistent; back off if
     * anything clips (a tower next door can). */
    for (int attempt = 0; attempt < 5; attempt++) {
        bool clipped = false;
        for (int i = 0; i < total; i++) pano[i] = INT16_MIN;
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
                /* A transient spike should not reduce gain for every band. */
                if (peak >= 500 && !spectrum(lo, spec, &peak)) continue;
#ifdef TH_CYD
                /* Wi-Fi comes in bursts: listen again. If something strong is
                 * always there, take this one step at a lower gain (about 1 dB
                 * an index) and leave every other carrier's reading alone. */
                for (int again = 0; again < 6 && peak >= 500; again++)
                    if (!spectrum(lo, spec, &peak)) break;
                int down = 0;
                while (peak >= 500 && down < 30 && rx->gain - down >= 10) {
                    down += 10;
                    th_radio_set_gain(rx->gain - down);
                    if (!spectrum(lo, spec, &peak)) break;
                }
                if (down) th_radio_set_gain(rx->gain);
                for (int i = 0; i < 2 * KEEP; i++) spec[i] += down;
                peak = 100;     /* dealt with: no gain change for the sweep */
#endif
                if (peak > maxpeak) maxpeak = peak;
                if (peak >= 500 && rx->gain > 8 && attempt < 4) { clipped = true; break; }
                /* Never subtract rounded GHz floats and floor to a bin. */
                int base = band_off[b] + (lo - bands[b].start) * BINS_PER_MHZ - KEEP;
                for (int i = 0; i < 2 * KEEP && base + i < band_off[b + 1]; i++)
                    pano[base + i] = (int16_t)(spec[i] * 10);
            }
        }
        if (clipped && rx->gain > 8) { rx->gain -= 8; continue; }
        if (attempt < 4 && !clipped && maxpeak < 40 && rx->gain + 8 <= th_radio_gain_max()) { rx->gain += 8; continue; }
        break;
    }

    /* Compare each band with its own noise floor. The C6 front end has
     * several dB of gain variation between PCS and AWS. */
    guess_t guess[MAX_GUESSES];
    int ng = 0;
    int quiet_idx = 0;
    float quiet_db = 1e9f;
    static const float std_w[] = {4.5f, 9.0f, 13.5f, 18.0f};
    for (int b = 0; b < NBANDS; b++) {
        int valid = 0;
        for (int j = band_off[b]; j < band_off[b + 1]; j++)
            if (pano[j] != INT16_MIN) sorted[valid++] = pano[j];
        if (!valid) continue;
        qsort(sorted, valid, sizeof(int16_t), cmp_i16);
        float floor = sorted[valid / 20] / 10.0f;
        /* Weak and adjoining 10 MHz FDD deployments may have no visible
         * edges. Test their nominal allocation centres as well. */
        if (bands[b].end <= 2360)
            for (int f = bands[b].start + 5; f + 5 <= bands[b].end; f += 10)
                propose(guess, &ng, (float)f, 9.0f, 1.0f);
        int run0 = -1, gap = 0;
        for (int i = band_off[b]; i <= band_off[b + 1]; i++) {
            float s = 0;
            int c = 0;
            for (int k = i - 2; k <= i + 2; k++)
                if (k >= band_off[b] && k < band_off[b + 1] && pano[k] != INT16_MIN) { s += pano[k] / 10.0f; c++; }
            s = c ? s / c : floor;
            if (i < band_off[b + 1] && c == 5 && s < quiet_db && i - band_off[b] > 12 && band_off[b + 1] - i > 12) {
                quiet_db = s;
                quiet_idx = i;
            }
            bool occ = i < band_off[b + 1] && pano[i] != INT16_MIN && s > floor + OCC_DB;
            if (occ) {
                if (run0 < 0) run0 = i;
                gap = 0;
            } else if (run0 >= 0 && (++gap > 3 || i == band_off[b + 1])) {
                int run1 = i - gap;
                float w = (run1 - run0 + 1) / (float)BINS_PER_MHZ;
                float lo_mhz = bands[b].start + (run0 - band_off[b]) / (float)BINS_PER_MHZ;
                float hi_mhz = lo_mhz + w;
                run0 = -1;
                if (w < 3.5f) continue;
                bool single = false;
                for (int k = 0; k < 4; k++)
                    if (fabsf(w - std_w[k]) < 1.2f) single = true;
                if (single) {
                    float mid = (lo_mhz + hi_mhz) / 2;
                    float grid = roundf(mid / 2.5f) * 2.5f;
                    if (fabsf(grid - mid) <= 0.35f) propose(guess, &ng, grid, w, 3);
                    propose(guess, &ng, mid, w, 2);
                    /* A single coarse edge bin can change the rounded raster point. */
                    propose(guess, &ng, mid - 0.1f, w, 1.5f);
                    propose(guess, &ng, mid + 0.1f, w, 1.5f);
                } else {
#ifdef TH_CYD
                    /* A strong carrier's skirts, or two that touch, blur the
                     * edges. Carriers sit on a 2.5 MHz grid: try the points
                     * the middle and the edges are near. */
                    float mid = (lo_mhz + hi_mhz) / 2, grid = roundf(mid / 2.5f) * 2.5f;
                    if (fabsf(grid - mid) <= 0.8f) propose(guess, &ng, grid, w, 2.5f);
                    for (int k = 0; k < 4; k++)
                        if (std_w[k] < w + 1)
                            for (int side = 0; side < 2; side++) {
                                float at = side ? hi_mhz - std_w[k] / 2 : lo_mhz + std_w[k] / 2;
                                grid = roundf(at / 2.5f) * 2.5f;
                                if (fabsf(grid - at) <= 1.3f) propose(guess, &ng, grid, std_w[k], 1.4f);
                            }
#endif
                    for (int k = 0; k < 4; k++)
                        if (std_w[k] < w) {
                            propose(guess, &ng, lo_mhz + std_w[k] / 2, std_w[k], 0);
                            propose(guess, &ng, hi_mhz - std_w[k] / 2, std_w[k], 0);
                        }
                }
            }
        }
    }

    /* Noise reference for levels: the quietest spot, through the same
     * decimating path the carriers are measured with. */
    float quiet_mhz = 0;
    for (int b = 0; b < NBANDS; b++)
        if (quiet_idx >= band_off[b] && quiet_idx < band_off[b + 1])
            quiet_mhz = bands[b].start + (quiet_idx - band_off[b]) / (float)BINS_PER_MHZ;
#ifdef TH_CYD
    (void)quiet_mhz;
    measure_floors(rx);
    th_scan_swept = true;
#else
    if (!ng || !quiet_mhz) return 0;
    float reference = 0;
    int refs = 0;
    for (int k = 0; k < 3; k++) {
        th_level_t lv;
        bool f;
        if (th_measure(quiet_mhz, rx, 0, &lv, NULL, &f)) {
            reference += lv.power_db;
            refs++;
        }
    }
    if (!refs) return 0;
    rx->floor_db = reference / refs;
#endif

    /* Confirm each guess by decoding its sync signals. */
#ifdef TH_CYD
    int nc = verify(rx, guess, ng, carriers, progress, cancel, ctx);
#else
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
        /* The sync pair occurs once per 5 ms. A one-off best match among
         * hundreds of SSS hypotheses is not enough to identify a cell. */
        struct { int pci; float cfo, quality; bool tdd; } seen[8];
        int nseen = 0, powers = 0;
        float power = 0;
        for (int burst = 0; burst < (nseen ? 48 : 20); burst++) {
            if (cancel && cancel(ctx)) return nc;
            if (progress && !burst) progress(&pr, ctx);
            th_level_t lv;
            th_cell_t cell;
            bool found;
            /* One segmented template already spans +/-45 kHz, enough
             * for a grid-aligned carrier and the board's crystal error. */
            if (!th_measure(car.mhz, rx, 0, &lv, &cell, &found)) continue;
            power += lv.power_db;
            powers++;
            if (!found) continue;
            for (int k = 0; k < nseen; k++) {
                if (seen[k].pci != cell.pci || seen[k].tdd != cell.tdd ||
                    fabsf(seen[k].cfo - cell.cfo_hz) > 5500 ||
                    (seen[k].quality < 0.40f && cell.sss_quality < 0.40f)) continue;
                car.pci = cell.pci;
                car.pcis_seen = 1;
                car.tdd = cell.tdd;
                car.snr_db = cell.snr_db;
                if (!rx->xtal_known) {
                    rx->xtal_ppb = (cell.cfo_hz + seen[k].cfo) * 500.0f / car.mhz;
                    rx->xtal_known = true;
                }
                break;
            }
            if (car.pci >= 0) break;
            if (nseen < 8) {
                seen[nseen].pci = cell.pci;
                seen[nseen].cfo = cell.cfo_hz;
                seen[nseen].quality = cell.sss_quality;
                seen[nseen++].tdd = cell.tdd;
            }
        }
        if (car.pci < 0) continue;
        car.band = th_band_name(car.mhz);
        car.level_db = (powers ? power / powers : 0) - rx->floor_db;
        bool dup2 = false;
        for (int c = 0; c < nc; c++)
            if (fabsf(carriers[c].mhz - car.mhz) < 0.15f) dup2 = true;
        if (!dup2 && nc < TH_MAX_CARRIERS) carriers[nc++] = car;
    }
#endif
    /* Strongest first. */
    for (int i = 1; i < nc; i++)
        for (int j = i; j > 0 && carriers[j].level_db > carriers[j - 1].level_db; j--) {
            th_carrier_t t = carriers[j];
            carriers[j] = carriers[j - 1];
            carriers[j - 1] = t;
        }
    return nc;
}

int th_pano_bands(void) { return NBANDS; }

bool th_pano(int band, th_pano_t *out) {
    if (!pano || band < 0 || band >= NBANDS) return false;
    int off = 0;
    for (int b = 0; b < band; b++) off += (bands[b].end - bands[b].start) * BINS_PER_MHZ;
    *out = (th_pano_t){bands[band].name, bands[band].start, bands[band].end, pano + off,
                       (bands[band].end - bands[band].start) * BINS_PER_MHZ};
    return true;
}
