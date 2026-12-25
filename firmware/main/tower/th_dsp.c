#include "th_dsp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef TH_CYD
bool th_iq_flip;
#endif

#define PI_F 3.14159265f
#define SCS 15000.0f
/* SSS-to-PSS start spacing: FDD adjacent symbols; TDD three symbols apart. */
static const float sss_gap[2] = {2192.0f / 30.72e6f, 6592.0f / 30.72e6f};
#define NTAPS 64
#define NSEG 8
#define SIN_BITS 10
#define SIN_N (1 << SIN_BITS)

static int16_t *sin_tab;                /* Q14, SIN_N entries (heap) */
static int16_t fir[NTAPS];              /* Q15 */
static float (*pss_f)[62][2];           /* PSS subcarrier values [3] (heap) */
static th_cs16 (*pss_t)[TH_NSYM];       /* PSS time waveform, Q11 [3] (heap) */
static int64_t pss_e[3];
static float *ewin;                     /* heap: BSS sits below the RF dump area */
static int8_t mS[31], mC[31], mZ[31];  /* SSS m-sequences, +-1 */
static const int seg_lo[NSEG + 1] = {0, 16, 33, 49, 66, 83, 99, 116, 133};

static void mseq(const int *taps, int ntaps, int8_t *out) {
    int x[31] = {0, 0, 0, 0, 1};
    for (int i = 0; i < 26; i++) {
        int s = 0;
        for (int t = 0; t < ntaps; t++) s += x[i + taps[t]];
        x[i + 5] = s & 1;
    }
    for (int i = 0; i < 31; i++) out[i] = (int8_t)(1 - 2 * x[i]);
}

static int sc_of(int n) { return n < 31 ? n - 31 : n - 30; } /* -31..-1, 1..31 */

void th_dsp_init(void) {
    if (!ewin) {
        ewin = malloc(sizeof(float) * TH_MAX_OUT);
        sin_tab = malloc(sizeof(int16_t) * SIN_N);
        pss_f = malloc(sizeof(float) * 3 * 62 * 2);
        pss_t = malloc(sizeof(th_cs16) * 3 * TH_NSYM);
    }
    for (int i = 0; i < SIN_N; i++) sin_tab[i] = (int16_t)lrintf(16383.0f * sinf(2 * PI_F * i / SIN_N));
    /* Hamming-windowed sinc, cutoff 0.65 MHz at 16 MS/s, unity DC gain. */
    float h[NTAPS], sum = 0;
    for (int k = 0; k < NTAPS; k++) {
        float t = k - (NTAPS - 1) / 2.0f, fc = 0.65e6f / TH_FS_IN;
        float s = t == 0 ? 2 * fc : sinf(2 * PI_F * fc * t) / (PI_F * t);
        h[k] = s * (0.54f - 0.46f * cosf(2 * PI_F * k / (NTAPS - 1)));
        sum += h[k];
    }
    for (int k = 0; k < NTAPS; k++) fir[k] = (int16_t)lrintf(32767.0f * h[k] / sum);

    static const int roots[3] = {25, 29, 34};
    for (int u = 0; u < 3; u++) {
        for (int n = 0; n < 62; n++) {
            int m = n < 31 ? n * (n + 1) : (n + 1) * (n + 2);
            float a = -PI_F * roots[u] * (float)(m % 126) / 63.0f;
            pss_f[u][n][0] = cosf(a);
            pss_f[u][n][1] = sinf(a);
        }
        float wave[TH_NSYM][2], peak = 0;
        for (int i = 0; i < TH_NSYM; i++) {
            float re = 0, im = 0, t = (float)i / TH_FS;
            for (int n = 0; n < 62; n++) {
                float a = 2 * PI_F * SCS * sc_of(n) * t, c = cosf(a), s = sinf(a);
                re += pss_f[u][n][0] * c - pss_f[u][n][1] * s;
                im += pss_f[u][n][0] * s + pss_f[u][n][1] * c;
            }
            wave[i][0] = re;
            wave[i][1] = im;
            if (fabsf(re) > peak) peak = fabsf(re);
            if (fabsf(im) > peak) peak = fabsf(im);
        }
        pss_e[u] = 0;
        for (int i = 0; i < TH_NSYM; i++) {
            pss_t[u][i].re = (int16_t)lrintf(2047.0f * wave[i][0] / peak);
            pss_t[u][i].im = (int16_t)lrintf(2047.0f * wave[i][1] / peak);
            pss_e[u] += (int64_t)pss_t[u][i].re * pss_t[u][i].re + (int64_t)pss_t[u][i].im * pss_t[u][i].im;
        }
    }

    static const int ts[] = {0, 2}, tc[] = {0, 3}, tz[] = {0, 1, 2, 4};
    mseq(ts, 2, mS);
    mseq(tc, 2, mC);
    mseq(tz, 4, mZ);
}

/* SSS sequence (+-1) for one hypothesis, 3GPP TS 36.211 6.11.2. */
static void sss_seq(int nid1, int nid2, int half, int8_t d[62]) {
    int qp = nid1 / 30, q = (nid1 + qp * (qp + 1) / 2) / 30, mp = nid1 + q * (q + 1) / 2;
    int m0 = mp % 31, m1 = (m0 + mp / 31 + 1) % 31;
    for (int n = 0; n < 31; n++) {
        int s0 = mS[(n + m0) % 31], s1 = mS[(n + m1) % 31];
        int c0 = mC[(n + nid2) % 31], c1 = mC[(n + nid2 + 3) % 31];
        int z0 = mZ[(n + m0 % 8) % 31], z1 = mZ[(n + m1 % 8) % 31];
        d[2 * n] = (int8_t)(half ? s1 * c0 : s0 * c0);
        d[2 * n + 1] = (int8_t)(half ? s0 * c1 * z1 : s1 * c1 * z0);
    }
}

int th_decimate(uint32_t *raw, int n, float shift_hz, th_cs16 *out, th_level_t *level) {
    th_cs16 *x = (th_cs16 *)raw;  /* in place: one 32-bit word per sample */
    uint32_t phase = 0;
    uint32_t step = (uint32_t)(int64_t)llroundf(-shift_hz / TH_FS_IN * 4294967296.0f);
    int peak = 0;
    int64_t raw_e = 0;
    for (int j = 0; j < n; j++) {
        uint32_t w = raw[j];
        int i = th_i(w), q = th_q(w);
        int ai = i < 0 ? -i : i, aq = q < 0 ? -q : q;
        if (ai > peak) peak = ai;
        if (aq > peak) peak = aq;
        raw_e += i * i + q * q;
        int s = sin_tab[phase >> (32 - SIN_BITS)];
        int c = sin_tab[((phase >> (32 - SIN_BITS)) + SIN_N / 4) & (SIN_N - 1)];
        /* (i + jq)(c + js) >> 14, scaled x8 so weak signals keep precision. */
        x[j].re = (int16_t)((i * c - q * s) >> 11);
        x[j].im = (int16_t)((i * s + q * c) >> 11);
        phase += step;
    }
    int m = 0;
    int64_t e = 0;
    for (int j = 0; j + NTAPS <= n && m < TH_MAX_OUT; j += TH_DEC, m++) {
        int32_t re = 0, im = 0;
        const th_cs16 *p = x + j;
        for (int k = 0; k < NTAPS; k++) {
            re += fir[k] * p[k].re;
            im += fir[k] * p[k].im;
        }
        out[m].re = (int16_t)(re >> 15);
        out[m].im = (int16_t)(im >> 15);
        e += (int64_t)out[m].re * out[m].re + (int64_t)out[m].im * out[m].im;
    }
    if (level) {
        level->peak = peak;
        level->raw_db = 10 * log10f((float)raw_e / n + 1e-9f);
        level->power_db = 10 * log10f((float)e / (m ? m : 1) / 64.0f + 1e-9f); /* undo x8 */
    }
    return m;
}

static inline uint32_t cmag(int64_t re, int64_t im) {
    /* alpha-max-plus-beta-min, about 4% error */
    uint64_t a = re < 0 ? -re : re, b = im < 0 ? -im : im;
    if (a < b) { uint64_t t = a; a = b; b = t; }
    return (uint32_t)((a * 61 + b * 25) >> 6 >> 8);
}

/* Reuse the mixer table instead of evaluating trigonometric functions
 * per sample on the C6 (no hardware floating-point unit). */
static uint32_t phase_step(float hz) {
    return (uint32_t)(int64_t)llroundf(hz * (4294967296.0f / TH_FS));
}

static void rotated(int u, float fo, th_cs16 *t) {
    uint32_t step = phase_step(fo), phase = 1u << (31 - SIN_BITS);
    for (int i = 0; i < TH_NSYM; i++, phase += step) {
        unsigned k = phase >> (32 - SIN_BITS);
        int s = sin_tab[k], c = sin_tab[(k + SIN_N / 4) & (SIN_N - 1)];
        int re = pss_t[u][i].re, im = pss_t[u][i].im;
        t[i].re = (int16_t)((re * c - im * s + 8192) >> 14);
        t[i].im = (int16_t)((re * s + im * c + 8192) >> 14);
    }
}

static void corr_segments(const th_cs16 *y, const th_cs16 *t, int64_t c[NSEG][2]) {
    for (int s = 0; s < NSEG; s++) {
        int32_t re = 0, im = 0;
        for (int i = seg_lo[s]; i < seg_lo[s + 1]; i++) {
            /* y * conj(t); |y| <= 4096, |t| <= 2047, 17 terms: fits int32 */
            re += y[i].re * t[i].re + y[i].im * t[i].im;
            im += y[i].im * t[i].re - y[i].re * t[i].im;
        }
        c[s][0] = re;
        c[s][1] = im;
    }
}

typedef struct {
    float metric, cfo;
    int nid2, pos;
} cand_t;

#define NCAND 6

static void demod(const th_cs16 *y, int n, float start, float cfo, float out[62][2]) {
    int i0 = (int)floorf(start);
    for (int k = 0; k < 62; k++) {
        float f = SCS * sc_of(k);
        uint32_t phase = phase_step(-f * (i0 - start) - cfo * i0) + (1u << (31 - SIN_BITS));
        uint32_t step = phase_step(-f - cfo);
        int64_t re = 0, im = 0;
        for (int i = 0; i < TH_NSYM && i0 + i < n; i++, phase += step) {
            unsigned ix = phase >> (32 - SIN_BITS);
            int s = sin_tab[ix], c = sin_tab[(ix + SIN_N / 4) & (SIN_N - 1)];
            re += y[i0 + i].re * c - y[i0 + i].im * s;
            im += y[i0 + i].re * s + y[i0 + i].im * c;
        }
        out[k][0] = (float)re / (16383 * TH_NSYM);
        out[k][1] = (float)im / (16383 * TH_NSYM);
    }
}

/* Once the crystal is calibrated, use a single coherent PSS filter.
 * The uncalibrated search needs multiple timing/frequency hypotheses. */
static cand_t locked_pss(const th_cs16 *y, int m, int u, float fo, th_cs16 *t) {
    rotated(u, fo, t);
    cand_t best = {.nid2 = u, .cfo = fo};
    /* Bound the 133-term complex dot product even at full-scale ADC input.
     * The template is Q11 and the filtered samples have 8x headroom. */
    for (int i = 0; i < TH_NSYM; i++) {
        t[i].re >>= 2;
        t[i].im >>= 2;
    }
    float scale = 16.0f / (float)pss_e[u];
    for (int k = 0; k < m; k++) {
        int32_t re = 0, im = 0;
        const th_cs16 *p = y + k;
        for (int i = 0; i < TH_NSYM; i++) {
            re += p[i].re * t[i].re + p[i].im * t[i].im;
            im += p[i].im * t[i].re - p[i].re * t[i].im;
        }
        float power = ((float)re * re + (float)im * im) * scale;
        if (power > best.metric * ewin[k]) {
            best.metric = power / ewin[k];
            best.pos = k;
        }
    }
    return best;
}

bool th_detect(const th_cs16 *y, int n, float cfo_center, float cfo_span, float threshold, th_cell_t *cell) {
    int m = n - TH_NSYM + 1;
    if (m <= 0) return false;
    int64_t e = 0;
    for (int i = 0; i < TH_NSYM; i++) e += (int64_t)y[i].re * y[i].re + (int64_t)y[i].im * y[i].im;
    for (int k = 0; k < m; k++) {
        ewin[k] = (float)e + 1;
        if (k + TH_NSYM < n) {
            e += (int64_t)y[k + TH_NSYM].re * y[k + TH_NSYM].re + (int64_t)y[k + TH_NSYM].im * y[k + TH_NSYM].im;
            e -= (int64_t)y[k].re * y[k].re + (int64_t)y[k].im * y[k].im;
        }
    }

    th_cs16 t[TH_NSYM];
    cand_t ref[2 * NCAND];
    int nref = 0;
    float top = 0;
    if (cfo_span == 0) {
        for (int u = 0; u < 3; u++) {
            cand_t hit = locked_pss(y, m, u, cfo_center, t);
            ref[nref++] = hit;
            if (hit.metric > top) top = hit.metric;
#ifdef TH_CYD
            /* The crystal drifts as the board warms up. 3 kHz off already
             * turns the SSS a quarter circle against the PSS and hides the
             * cell, so also try the offset this PSS itself shows. */
            int64_t c[NSEG][2];
            rotated(u, cfo_center, t);
            corr_segments(y + hit.pos, t, c);
            float sre = 0, sim = 0;
            for (int s = 0; s + 1 < NSEG; s++) {
                float ar = c[s + 1][0], ai = c[s + 1][1], br = c[s][0], bi = c[s][1];
                sre += ar * br + ai * bi;
                sim += ai * br - ar * bi;
            }
            float off = atan2f(sim, sre) / (2 * PI_F * (133.0f / NSEG) / TH_FS);
            if (fabsf(off) > 300 && fabsf(off) < 8500) {
                hit.cfo += off;
                ref[nref++] = hit;
            }
#endif
        }
    } else {
    /* Stage 1: 8 segments of ~8 us, combined non-coherently, tolerate about
     * +-45 kHz each; hypotheses every 70 kHz cover the span. */
    cand_t cand[NCAND] = {0};
    int nf = cfo_span <= 45e3f ? 0 : (int)(cfo_span / 70e3f + 0.999f);
    for (int u = 0; u < 3; u++)
        for (int fi = -nf; fi <= nf; fi++) {
            float fo = cfo_center + fi * 70e3f;
            rotated(u, fo, t);
            float best = 0;
            int bk = 0;
            for (int k = 0; k < m; k++) {
                int64_t c[NSEG][2];
                corr_segments(y + k, t, c);
                uint64_t acc = 0;
                for (int s = 0; s < NSEG; s++) acc += cmag(c[s][0], c[s][1]);
                /* acc carries a >>8 from cmag */
                float met = (float)acc * (float)acc * 65536.0f / ((float)ewin[k] * (float)pss_e[u]);
                if (met > best) { best = met; bk = k; }
            }
            int64_t c[NSEG][2];
            corr_segments(y + bk, t, c);
            float sre = 0, sim = 0;
            for (int s = 0; s + 1 < NSEG; s++) {
                float ar = c[s + 1][0], ai = c[s + 1][1], br = c[s][0], bi = c[s][1];
                sre += ar * br + ai * bi;
                sim += ai * br - ar * bi;
            }
            float cfo = fo + atan2f(sim, sre) / (2 * PI_F * (133.0f / NSEG) / TH_FS);
            /* keep the NCAND best */
            int w = 0;
            for (int j = 1; j < NCAND; j++) if (cand[j].metric < cand[w].metric) w = j;
            if (best > cand[w].metric) cand[w] = (cand_t){best, cfo, u, bk};
        }

    /* Stage 2: coherent search on a fine grid around each candidate
     * (+-45 kHz, +-12 samples). A Zadoff-Chu PSS also correlates at a shifted
     * time when the frequency is off by about two subcarriers, so keep both the
     * best point and the best point away from it; stage 3 picks via the SSS. */
    for (int j = 0; j < NCAND; j++) {
        if (cand[j].metric < 0.2f) continue; /* noise stays below ~0.15 */
        cand_t grid[31];
        for (int g = 0; g < 31; g++) {
            float f = cand[j].cfo + (g - 15) * 3e3f;
            rotated(cand[j].nid2, f, t);
            grid[g] = (cand_t){0, f, cand[j].nid2, 0};
            for (int k = cand[j].pos - 12; k <= cand[j].pos + 12; k++) {
                if (k < 0 || k >= m) continue;
                int64_t c[NSEG][2];
                corr_segments(y + k, t, c);
                int64_t re = 0, im = 0;
                for (int s = 0; s < NSEG; s++) { re += c[s][0]; im += c[s][1]; }
                float met = ((float)re * re + (float)im * im) / ((float)ewin[k] * (float)pss_e[cand[j].nid2]);
                if (met > grid[g].metric) { grid[g].metric = met; grid[g].pos = k; }
            }
        }
        int b0 = 0, b1 = -1;
        for (int g = 1; g < 31; g++) if (grid[g].metric > grid[b0].metric) b0 = g;
        for (int g = 0; g < 31; g++)
            if (abs(g - b0) > 6 && (b1 < 0 || grid[g].metric > grid[b1].metric)) b1 = g;
        for (int pick = 0; pick < 2; pick++) {
            int g = pick ? b1 : b0;
            if (g < 0) continue;
            cand_t b = grid[g];
            bool dup = false;
            for (int r = 0; r < nref; r++)
                if (ref[r].nid2 == b.nid2 && abs(ref[r].pos - b.pos) < 3 && fabsf(ref[r].cfo - b.cfo) < 5e3f) {
                    if (b.metric > ref[r].metric) ref[r] = b;
                    dup = true;
                }
            if (!dup) ref[nref++] = b;
            if (b.metric > top) top = b.metric;
        }
    }
    }
    if (top < threshold) return false;

    /* Stage 3: the PSS cannot tell an offset of ~2 subcarriers from a timing
     * shift; decode the SSS under each strong candidate and keep the best. */
    bool any = false;
    float bestq = -1;
    for (int r = 0; r < nref; r++)
    for (int tdd = 0; tdd < 2; tdd++) {
        if (ref[r].metric < 0.6f * top) continue;
        float sss_start = ref[r].pos - sss_gap[tdd] * TH_FS;
        if (sss_start < 0) {
            if (!any) {
                *cell = (th_cell_t){.pci = -1, .nid1 = -1, .nid2 = ref[r].nid2, .pos = ref[r].pos,
                                    .metric = ref[r].metric, .cfo_hz = ref[r].cfo};
                any = true;
            }
            continue;
        }
        float P[62][2], S[62][2], H[62][2], z[62];
        demod(y, n, (float)ref[r].pos, ref[r].cfo, P);
        demod(y, n, sss_start, ref[r].cfo, S);
        float hp = 0, dn = 0, zn = 0;
        for (int k = 0; k < 62; k++) {
            const float *d = pss_f[ref[r].nid2][k];
            H[k][0] = P[k][0] * d[0] + P[k][1] * d[1]; /* P / d = P * conj(d) */
            H[k][1] = P[k][1] * d[0] - P[k][0] * d[1];
            hp += H[k][0] * H[k][0] + H[k][1] * H[k][1];
            if (k) {
                float a = H[k][0] - H[k - 1][0], b = H[k][1] - H[k - 1][1];
                dn += a * a + b * b;
            }
            zn += S[k][0] * S[k][0] + S[k][1] * S[k][1];
        }
        /* Neighbouring tones see almost the same channel. Smooth the noisy
         * PSS estimate before equalising the SSS, keeping the DC gap intact. */
        float smooth_hp = 0;
        for (int k = 0; k < 62; k++) {
            float re = 0, im = 0;
            int count = 0;
            for (int j = k - 2; j <= k + 2; j++) {
                if (j < 0 || j >= 62 || (j < 31) != (k < 31)) continue;
                re += H[j][0];
                im += H[j][1];
                count++;
            }
            re /= count;
            im /= count;
            smooth_hp += re * re + im * im;
            z[k] = S[k][0] * re + S[k][1] * im;
        }
        float bs = -1e30f;
        int bh = 0, bn = 0;
        for (int h = 0; h < 2; h++)
            for (int i = 0; i < 168; i++) {
                int8_t q[62];
                sss_seq(i, ref[r].nid2, h, q);
                float s = 0;
                for (int k = 0; k < 62; k++) s += q[k] * z[k];
                if (s > bs) { bs = s; bh = h; bn = i; }
            }
        float quality = bs / (sqrtf(zn * smooth_hp) + 1e-9f);
        if (quality > bestq) {
            bestq = quality;
            float noise = dn / 2 + 1e-9f;
            *cell = (th_cell_t){
                .pci = 3 * bn + ref[r].nid2, .nid1 = bn, .tdd = tdd, .nid2 = ref[r].nid2, .subframe = bh ? 5 : 0,
                .pos = ref[r].pos, .metric = ref[r].metric, .sss_quality = quality, .cfo_hz = ref[r].cfo,
                .snr_db = 10 * log10f(hp / noise),
                /* /64 undoes the x8 scaling of th_decimate */
                .sync_db = 10 * log10f(hp / 62 / 64.0f + 1e-9f),
            };
            any = true;
        }
    }
    return any;
}
