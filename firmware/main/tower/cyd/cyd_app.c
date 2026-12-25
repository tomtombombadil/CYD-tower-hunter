/* Tower Hunter for the Cheap Yellow Display (ESP32 and ESP32-S3, touch screen).
 *
 * HUNT   one carrier: level meter, cell ID, and a graph of the last minutes
 * LIST   every carrier found, with live levels side by side
 * BANDS  the last sweep drawn as a spectrum, one strip per band
 * SCAN   sweep the bands again
 * SETUP  touch calibration and display options
 *
 * The BOOT button works too: tap = next carrier, hold = rescan, hold for
 * five seconds = touch calibration.
 * The radio, sweep and LTE detector are shared with the ESP32-C6 version
 * (th_scan.c, th_dsp.c). Receive only: nothing in this app transmits.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cyd_hw.h"
#include "cyd_ui.h"
#include "th_app.h"
#include "th_dsp.h"
#include "th_scan.h"

#ifndef CYD_VERSION
#define CYD_VERSION "dev"
#endif

#define HDR_H S(18)
#define TAB_H S(40)
#define BODY_Y (HDR_H + S(4))
#define BODY_END (UI_H - TAB_H - 4)

typedef enum { SCR_HUNT, SCR_LIST, SCR_BANDS, SCR_SCAN, SCR_SETUP, NSCREENS } screen_t;
static const char *const tab_name[NSCREENS] = {"HUNT", "LIST", "BANDS", "SCAN", "SETUP"};

/* --- state --------------------------------------------------------------- */
static th_rx_state_t rx;
static int scan_gain;           /* the gain rx.floor_db was measured at */
static float screen_noise;      /* dB the display would add, measured each scan */
static int start_gain;          /* where every scan starts looking for its gain */
static th_carrier_t carriers[TH_MAX_CARRIERS];
static int ncar, cur;
static screen_t screen = SCR_SCAN;
static bool leave;              /* the current screen should return */
static bool pending_cal;
static float pending_hunt_mhz;
static bool host_paused;
static void (*stock_handler)(char *line);

typedef struct {
    uint32_t size;              /* a changed struct is not loaded */
    float cal[6];               /* screen x = c0 u + c1 v + c2, y = c3 u + c4 v + c5 */
    bool cal_ok, iq_flip;
    hw_panel_opts_t panel;
} settings_t;
static settings_t cfg;
static void cfg_save(void) { hw_save("cyd", &cfg, sizeof(cfg)); }

static void xtal_load(void) {
    int32_t v;
    if (hw_load("cyd_xtal", &v, sizeof(v)) && v >= -24000 && v <= 24000) {
        rx.xtal_ppb = (float)v;
        rx.xtal_known = true;
    }
}
static void xtal_save(void) {
    int32_t v = (int32_t)lrintf(rx.xtal_ppb);
    hw_save("cyd_xtal", &v, sizeof(v));
}

static void go(screen_t s) {
    screen = s;
    leave = true;
}

/* --- serial --------------------------------------------------------------- */
/* One JSON line per reading, the same as the C6 version's. */
static void __attribute__((format(printf, 1, 2))) logf_line(const char *fmt, ...) {
    if (host_paused) return;
    char s[240];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof(s) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(s) - 2) n = sizeof(s) - 2;
    s[n++] = '\n';
    int64_t deadline = hw_us() + 20000;
    size_t done = 0;
    while (done < (size_t)n && hw_us() < deadline) done += hw_try_send(s + done, n - done);
}

/* The carrier's row in the list, added if it is new. */
static int carrier_at(float mhz) {
    for (int i = 0; i < ncar; i++)
        if (fabsf(carriers[i].mhz - mhz) < 0.05f) return i;
    int i = ncar < TH_MAX_CARRIERS ? ncar++ : ncar - 1;
    carriers[i] = (th_carrier_t){.mhz = mhz, .band = th_band_name(mhz), .pci = -1};
    return i;
}

/* "TH ..." commands are ours; anything else is a stock ESP-SDR command, which
 * pauses the app so the host owns the radio. */
static void poll_serial(void) {
    static char line[160];
    while (hw_poll_line(line, sizeof(line)) == 1) {
        float f;
        if (!strcmp(line, "TH RESUME")) {
            host_paused = false;
        } else if (!strcmp(line, "TH SCAN")) {
            host_paused = false;
            go(SCR_SCAN);
        } else if (!strcmp(line, "TH CAL")) {
            host_paused = false;
            pending_cal = leave = true;
        } else if (sscanf(line, "TH HUNT %f", &f) == 1 && isfinite(f) && f >= 100 && f <= 5997) {
            host_paused = false;
            pending_hunt_mhz = f;
            go(SCR_HUNT);
        } else {
            host_paused = true;
            stock_handler(line);
        }
    }
}

/* --- input ---------------------------------------------------------------- */
typedef enum { ACT_NONE, ACT_NEXT, ACT_RESCAN, ACT_TAB, ACT_BODY } act_t;
typedef struct {
    act_t type;
    int tab, x, y;              /* x, y in screen pixels */
} action_t;

static action_t next_action(void) {
    hw_event_t e;
    action_t a = {0};
    if (!hw_event(&e)) return a;
    if (e.type == EV_TAP) a.type = ACT_NEXT;
    if (e.type == EV_HOLD) a.type = ACT_RESCAN;
    if (e.type == EV_LONG && HW_TOUCH_CAL) pending_cal = leave = true;
    if (e.type == EV_TOUCH && cfg.cal_ok) {
        float x = cfg.cal[0] * e.x + cfg.cal[1] * e.y + cfg.cal[2];
        float y = cfg.cal[3] * e.x + cfg.cal[4] * e.y + cfg.cal[5];
        if (cfg.panel.rotate180) { x = UI_W - 1 - x; y = UI_H - 1 - y; }
        a.x = x < 0 ? 0 : x >= UI_W ? UI_W - 1 : (int)x;
        a.y = y < 0 ? 0 : y >= UI_H ? UI_H - 1 : (int)y;
        a.type = a.y >= UI_H - TAB_H ? ACT_TAB : ACT_BODY;
        a.tab = a.x * NSCREENS / UI_W;
    }
    return a;
}

/* Handles what means the same on every screen. True if the action was used. */
static bool common_action(const action_t *a) {
    if (a->type == ACT_RESCAN) { go(SCR_SCAN); return true; }
    if (a->type == ACT_TAB && a->tab != (int)screen) { go((screen_t)a->tab); return true; }
    return false;
}

/* --- shared drawing ------------------------------------------------------- */
static void __attribute__((format(printf, 2, 3))) header(uint16_t color, const char *fmt, ...) {
    char s[48];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);
    int th = ui_font_h(FONT_SMALL);
    ui_fill(0, 0, S(4), HDR_H, color);
    ui_text(S(4), 0, FONT_SMALL, C_BLACK, color, UI_W - S(4), "%s", s);
    ui_fill(S(4), th, UI_W - S(4), HDR_H - th, color);
}

static void button(int x, int w, const char *label, uint16_t fg, uint16_t bg) {
    int y = UI_H - TAB_H, tw = (int)strlen(label) * ui_font_w(FONT_SMALL);
    ui_fill(x, y, 1, TAB_H, C_BLACK);
    ui_fill(x + 1, y, w - 2, TAB_H, bg);
    ui_fill(x + w - 1, y, 1, TAB_H, C_BLACK);
    ui_text(x + (w - tw) / 2, y + (TAB_H - ui_font_h(FONT_SMALL)) / 2, FONT_SMALL, fg, bg, 0, "%s", label);
}

static void tabs(void) {
    int w = UI_W / NSCREENS;
    for (int i = 0; i < NSCREENS; i++)
        button(i * w, w, tab_name[i], i == (int)screen ? C_BLACK : C_WHITE, i == (int)screen ? C_GREEN : C_PANEL);
}

static void clear_body(void) { ui_fill(0, HDR_H, UI_W, UI_H - HDR_H - TAB_H, C_BLACK); }

static uint16_t level_color(float l) { return l > 35 ? C_GREEN : l > 15 ? C_AMBER : C_RED; }
static float frac60(float l) { return l <= 0 ? 0 : l >= 60 ? 1 : l / 60; }

/* 0 to 60 dB bar; `peak` draws a tick when it is above 0. */
static void meter(int x, int y, int w, int h, float level, float peak) {
    int fw = (int)(frac60(level) * w);
    ui_fill(x, y, fw, h, level_color(level));
    ui_fill(x + fw, y, w - fw, h, C_PANEL);
    if (peak > 0) ui_fill(x + (int)(frac60(peak) * (w - 2)), y, 2, h, C_CYAN);
}

static void no_carriers(void) {
    header(C_AMBER, "NO LTE FOUND");
    clear_body();
    ui_text(S(10), BODY_Y + S(20), FONT_MEDIUM, C_AMBER, C_BLACK, 0, "No LTE found");
    ui_text(S(10), BODY_Y + S(56), FONT_SMALL, C_WHITE, C_BLACK, 0, "Try a window, or outside.");
    ui_text(S(10), BODY_Y + S(76), FONT_SMALL, C_DIM, C_BLACK, 0, "Then tap SCAN.");
    ui_text(S(10), BODY_Y + S(112), FONT_SMALL, C_DIM, C_BLACK, 0, "gain %d  noise %.0f dB", rx.gain, rx.floor_db);
    ui_text(S(10), BODY_Y + S(130), FONT_SMALL, th_capture_errors ? C_AMBER : C_DIM, C_BLACK, 0,
            "radio errors %u of %u", th_capture_errors, th_captures);
    tabs();
}

/* Spectrum strips from the last sweep, one per band, between y0 and y1.
 * only >= 0 redraws that band alone. */
static void band_strips(int y0, int y1, int only, bool labels) {
    static uint8_t top[UI_W];
    static uint16_t col[UI_W];
    int n = th_pano_bands(), each = (y1 - y0) / n, th = ui_font_h(FONT_SMALL), w = UI_W - 12;
    for (int b = 0; b < n; b++) {
        if (only >= 0 && b != only) continue;
        th_pano_t p;
        if (!th_pano(b, &p)) continue;
        int y = y0 + b * each, gy = labels ? y + th : y + 1, gh = y + each - gy - S(3);
        /* Noise floor: the quietest whole megahertz swept so far. */
        float floor_db = 1e9f;
        for (int i = 0; i + 16 <= p.bins; i += 16) {
            float s = 0;
            int c = 0;
            for (int k = i; k < i + 16; k++)
                if (p.db10[k] != INT16_MIN) { s += p.db10[k] / 10.0f; c++; }
            if (c == 16 && s / 16 < floor_db) floor_db = s / 16;
        }
        int cells = 0;
        for (int i = 0; i < ncar; i++) cells += carriers[i].mhz >= p.start_mhz && carriers[i].mhz <= p.end_mhz;
        for (int x = 0; x < w; x++) {
            int k0 = x * p.bins / w, k1 = (x + 1) * p.bins / w;
            if (k1 <= k0) k1 = k0 + 1;
            float s = 0;
            int c = 0;
            for (int k = k0; k < k1 && k < p.bins; k++)
                if (p.db10[k] != INT16_MIN) { s += p.db10[k] / 10.0f; c++; }
            float over = c ? s / c - floor_db : 0;
            int hh = c ? 1 + (int)(over / 25 * gh) : 0;
            top[x] = (uint8_t)(hh < 0 ? 0 : hh > gh ? gh : hh);
            col[x] = over > 3 ? C_CYAN : C_DIM;
            float mhz = p.start_mhz + (x + 0.5f) * (p.end_mhz - p.start_mhz) / w;
            for (int i = 0; i < ncar && labels; i++)
                if (fabsf(mhz - carriers[i].mhz) <= (carriers[i].width_mhz > 1 ? carriers[i].width_mhz : 2) / 2)
                    col[x] = C_GREEN;
        }
        if (labels) {
            char found[32] = "";
            if (cells) snprintf(found, sizeof(found), "%d found", cells);
            ui_text(6, y, FONT_SMALL, C_WHITE, C_BLACK, UI_W - 6, "%-6s%d-%d MHz  %s", p.name, p.start_mhz, p.end_mhz, found);
        }
        ui_graph(6, gy, w, gh, top, col, 0);
    }
}

/* --- host mode ------------------------------------------------------------- */
/* Runs while a PC program owns the radio. Returns true if that happened, so
 * the screen redraws itself. */
static bool service_host(void) {
    poll_serial();
    if (!host_paused) return false;
    header(C_AMBER, "PC HAS THE RADIO   tap: resume");
    while (host_paused) {
        poll_serial();
        if (next_action().type != ACT_NONE) host_paused = false;
        hw_sleep_ms(5);
    }
    th_radio_set_bandwidth(12);
    th_radio_set_gain(rx.gain);
    return true;
}

/* --- touch calibration ------------------------------------------------------ */
#if HW_TOUCH_CAL
static void cross(int x, int y, uint16_t c) {
    ui_fill(x - S(10), y - 1, S(20) + 1, 3, c);
    ui_fill(x - 1, y - S(10), 3, S(20) + 1, c);
}

/* Solves a*u + b*v + c = z through three points. */
static bool solve3(const float u[3], const float v[3], const float z[3], float out[3]) {
    float d = u[0] * (v[1] - v[2]) + u[1] * (v[2] - v[0]) + u[2] * (v[0] - v[1]);
    if (fabsf(d) < 1e5f) return false;      /* points nearly in line: bad taps */
    out[0] = (z[0] * (v[1] - v[2]) + z[1] * (v[2] - v[0]) + z[2] * (v[0] - v[1])) / d;
    out[1] = (z[0] * (u[2] - u[1]) + z[1] * (u[0] - u[2]) + z[2] * (u[1] - u[0])) / d;
    out[2] = z[0] - out[0] * u[0] - out[1] * v[0];
    return true;
}

static void calibrate(void) {
    const int m = S(24);
    const int tx[4] = {m, UI_W - 1 - m, m, UI_W - 1 - m}, ty[4] = {m, m, UI_H - 1 - m, UI_H - 1 - m};
    for (int attempt = 0; attempt < 3; attempt++) {
        ui_fill(0, 0, UI_W, UI_H, C_BLACK);
        ui_text(S(40), S(80), FONT_MEDIUM, C_WHITE, C_BLACK, 0, "TOUCH SETUP");
        ui_text(S(40), S(108), FONT_SMALL, C_WHITE, C_BLACK, 0,
                attempt ? "That was off. Once more:" : "Tap each cross as it shows");
        ui_text(S(40), S(128), FONT_SMALL, C_DIM, C_BLACK, 0, "BOOT button: skip");
        /* USB pulls the BOOT line about as it connects: no skipping yet. */
        hw_event_t e;
        hw_sleep_ms(1000);
        while (hw_event(&e)) {}
        float u[4], v[4];
        for (int i = 0; i < 4; i++) {
            cross(tx[i], ty[i], C_AMBER);
            int64_t deadline = hw_us() + 60000000;
            do {
                hw_sleep_ms(10);
                if (!hw_event(&e)) e.type = EV_NONE;
                /* Skipped, or nobody there: run on the BOOT button alone. */
                if (e.type == EV_TAP || e.type == EV_HOLD || hw_us() > deadline) return;
            } while (e.type != EV_TOUCH);
            u[i] = e.x;
            v[i] = e.y;
            cross(tx[i], ty[i], C_BLACK);
        }
        /* The saved map is for the unturned screen. */
        float X[4], Y[4], cal[6];
        for (int i = 0; i < 4; i++) {
            X[i] = cfg.panel.rotate180 ? UI_W - 1 - tx[i] : tx[i];
            Y[i] = cfg.panel.rotate180 ? UI_H - 1 - ty[i] : ty[i];
        }
        if (!solve3(u, v, X, cal) || !solve3(u, v, Y, cal + 3)) continue;
        /* The fourth cross checks the other three. */
        float ex = cal[0] * u[3] + cal[1] * v[3] + cal[2] - X[3], ey = cal[3] * u[3] + cal[4] * v[3] + cal[5] - Y[3];
        if (fabsf(ex) > S(25) || fabsf(ey) > S(25)) continue;
        memcpy(cfg.cal, cal, sizeof(cal));
        cfg.cal_ok = true;
        cfg_save();
        return;
    }
}
#else
static void calibrate(void) {}
#endif

/* --- scan ------------------------------------------------------------------ */
static int scan_found;
static bool scan_hunt_now;
static const char *scan_phase;
static int scan_step, scan_band;

static void scan_buttons(void) {
    button(0, UI_W / 2, "HUNT NOW", scan_found ? C_BLACK : C_DIM, scan_found ? C_GREEN : C_PANEL);
    button(UI_W / 2, UI_W / 2, "CANCEL", C_WHITE, C_PANEL);
}

static void scan_progress(const th_scan_progress_t *p, void *ctx) {
    (void)ctx;
    bool fresh = p->phase != scan_phase;
    const int strips_y = S(68);
    if (fresh) {
        clear_body();
        scan_step = -1;
        scan_band = -1;
    }
    if (fresh || p->found != scan_found) {
        scan_found = p->found;
        scan_buttons();
        if (!strcmp(p->phase, "verify")) band_strips(strips_y, BODY_END, -1, false);
    }
    scan_phase = p->phase;
    header(C_CYAN, "SCAN  %s  %d/%d", p->phase, p->step + 1, p->steps);
    ui_text(S(6), S(20), FONT_MEDIUM, C_WHITE, C_BLACK, S(140), "%6.1f MHz", p->mhz);
    ui_text(X(160), S(26), FONT_SMALL, C_DIM, C_BLACK, S(56), "%s", th_band_name(p->mhz));
    if (!strcmp(p->phase, "verify"))
        ui_text(X(216), S(26), FONT_SMALL, C_GREEN, C_BLACK, S(102), "found: %d", p->found);
    int w = p->steps ? (UI_W - 12) * (p->step + 1) / p->steps : 0;
    ui_fill(6, S(48), w, S(12), C_CYAN);
    ui_fill(6 + w, S(48), UI_W - 12 - w, S(12), C_PANEL);
    if (p->step == scan_step) return;
    scan_step = p->step;
    if (!strcmp(p->phase, "sweep")) {
        /* This step isn't captured yet: draw what the last one added. */
        int band = 0;
        th_pano_t q;
        while (band < th_pano_bands() - 1 && th_pano(band, &q) && (p->mhz < q.start_mhz || p->mhz > q.end_mhz + 5)) band++;
        if (scan_band < 0) band_strips(strips_y, BODY_END, -1, false);
        else band_strips(strips_y, BODY_END, scan_band, false);
        scan_band = band;
    }
    logf_line("{\"event\":\"progress\",\"phase\":\"%s\",\"step\":%d,\"steps\":%d,\"mhz\":%.1f,\"gain\":%d,\"found\":%d}",
              p->phase, p->step, p->steps, p->mhz, rx.gain, p->found);
}

static bool scan_cancel(void *ctx) {
    (void)ctx;
    hw_sleep_ms(1);
    if (service_host()) {       /* redraw on the next progress call */
        scan_phase = NULL;
        th_radio_set_gain(rx.gain);
    }
    action_t a = next_action();
    if (a.type == ACT_RESCAN) return true;
    if (scan_found && (a.type == ACT_NEXT || (a.type == ACT_TAB && a.x < UI_W / 2))) return scan_hunt_now = true;
    if (a.type == ACT_TAB && a.x >= UI_W / 2) return true;
    return leave;               /* a serial command wants another screen */
}

static void do_scan(void) {
    static th_carrier_t fresh[TH_MAX_CARRIERS];
    th_rx_state_t before = rx;
    /* Start each scan the same way: what the last one ended with (a gain
     * turned down by a passing burst) must not carry over. */
    rx.gain = start_gain;
    th_captures = th_capture_errors = 0;
    th_scan_known(carriers, ncar);
    scan_found = 0;
    scan_phase = NULL;
    scan_hunt_now = false;
    leave = false;
    memset(fresh, 0, sizeof(fresh));
    logf_line("{\"event\":\"scan_start\"}");
    header(C_CYAN, "SCAN  measuring the noise");
    clear_body();
    scan_buttons();
    int n = th_scan(&rx, fresh, scan_progress, scan_cancel, NULL);
    if (n && (!before.xtal_known || fabsf(rx.xtal_ppb - before.xtal_ppb) > 200)) xtal_save();
    if (th_scan_swept) {
        if (HW_QUIET) {         /* the same quiet spot, with and without the display */
            float power[2] = {0, 0};
            th_radio_set_gain(rx.gain);
            for (int k = 0; k < 16; k++) {
                th_level_t lv;
                bool f;
                hw_quiet(k & 1);
                if (th_measure(2060, &rx, 0, &lv, NULL, &f)) power[k & 1] += lv.power_db / 8;
            }
            hw_quiet(true);
            screen_noise = power[0] - power[1];
        }
        scan_gain = rx.gain;    /* the sweep finished: levels use its floor */
        memcpy(carriers, fresh, sizeof(carriers));
        ncar = n;
        cur = 0;
    } else {                    /* cancelled during the sweep: keep the old list */
        rx = before;
    }
    for (int i = 0; i < n; i++)
        logf_line("{\"event\":\"carrier\",\"mhz\":%.1f,\"band\":\"%s\",\"pci\":%d,\"pcis\":%d,\"tdd\":%d,"
                  "\"level_db\":%.1f,\"snr_db\":%.1f,\"width_mhz\":%.1f}",
                  carriers[i].mhz, carriers[i].band, carriers[i].pci, carriers[i].pcis_seen, carriers[i].tdd,
                  carriers[i].level_db, carriers[i].snr_db, carriers[i].width_mhz);
    logf_line("{\"event\":\"scan_done\",\"carriers\":%d,\"xtal_ppb\":%.0f,\"gain\":%d,\"floor_db\":%.1f,"
              "\"floors\":[%.1f,%.1f,%.1f,%.1f],\"screen_db\":%.1f,"
              "\"captures\":%u,\"errors\":%u}", ncar, rx.xtal_ppb, rx.gain, rx.floor_db,
              th_floor(&rx, 1960), th_floor(&rx, 2140), th_floor(&rx, 2355), th_floor(&rx, 2600), screen_noise, th_captures, th_capture_errors);
    if (!leave) screen = scan_hunt_now || ncar == 1 ? SCR_HUNT : SCR_LIST;
}

/* --- hunt ------------------------------------------------------------------ */
#define HIST (UI_W - 12)        /* one column per HIST_MS */
#define HIST_MS 500
#define HINT_Y S(108)
#define GRAPH_Y S(126)
static float hist[HIST];
static int hist_n;

static void hunt_graph(void) {
    static uint8_t top[HIST];
    static uint16_t col[HIST];
    int h = BODY_END - GRAPH_Y;
    memset(top, 0, sizeof(top));
    for (int i = 0; i < hist_n; i++) {
        int x = HIST - hist_n + i;
        top[x] = (uint8_t)(1 + frac60(hist[i]) * (h - 1));
        col[x] = level_color(hist[i]);
    }
    ui_graph(6, GRAPH_Y, HIST, h, top, col, h / 3);     /* lines at 20 and 40 dB */
}

static void hunt_static(void) {
    th_carrier_t *c = &carriers[cur];
    header(C_GREEN, "HUNT %d/%d  %s  %.1f MHz", cur + 1, ncar, c->band, c->mhz);
    clear_body();
    ui_text(S(6), S(21), FONT_SMALL, C_DIM, C_BLACK, 0, "CELL ID");
    ui_text(X(100), S(21), FONT_SMALL, C_DIM, C_BLACK, 0, "LEVEL");
    ui_text(X(100) + 3 * ui_font_w(FONT_BIG) + S(3), S(68), FONT_SMALL, C_DIM, C_BLACK, 0, "dB");
    ui_text(X(214), S(27), FONT_SMALL, C_DIM, C_BLACK, 0, "SNR");
    ui_text(X(214), S(53), FONT_SMALL, C_DIM, C_BLACK, 0, "PEAK");
    if (ncar > 1) {
        ui_text(S(6), HINT_Y, FONT_SMALL, C_WHITE, C_BLACK, 0, "< PREV");
        ui_text(UI_W - S(6) - 6 * ui_font_w(FONT_SMALL), HINT_Y, FONT_SMALL, C_WHITE, C_BLACK, 0, "NEXT >");
    }
    hunt_graph();
    tabs();
}

static void hunt_draw(float level, float peak, int pci, float snr, int npci, bool tdd, int age_s) {
    (void)tdd;
    int big = 3 * ui_font_w(FONT_BIG);
    if (pci >= 0) ui_text(S(6), S(38), FONT_BIG, age_s > 8 ? C_DIM : C_WHITE, C_BLACK, big, "%d", pci);
    else ui_text(S(6), S(38), FONT_BIG, C_DIM, C_BLACK, big, "---");
    ui_text(X(100), S(38), FONT_BIG, level_color(level), C_BLACK, big, "%+.0f", level);
    if (snr > -50 && age_s <= 8) ui_text(X(214) + S(38), S(22), FONT_MEDIUM, C_WHITE, C_BLACK, S(62), "%.0f", snr);
    else ui_text(X(214) + S(38), S(22), FONT_MEDIUM, C_DIM, C_BLACK, S(62), "--");
    ui_text(X(214) + S(38), S(48), FONT_MEDIUM, C_CYAN, C_BLACK, S(62), "%+.0f", peak);
    char seen[32] = "no ID yet";
    if (pci >= 0 && age_s < 100) snprintf(seen, sizeof(seen), "ID %ds ago", age_s);
    else if (pci >= 0) snprintf(seen, sizeof(seen), "ID %dm ago", age_s / 60 > 99 ? 99 : age_s / 60);
    ui_text(X(214), S(75), FONT_SMALL, C_DIM, C_BLACK, S(104), "%s", seen);
    meter(6, S(93), UI_W - 12, S(12), level, peak);
    int secs = hist_n * HIST_MS / 1000;
    char more[32] = "";
    if (npci > 1) snprintf(more, sizeof(more), "+%d cell%s ", npci - 1, npci > 2 ? "s" : "");
    ui_text(S(74), HINT_Y, FONT_SMALL, C_DIM, C_BLACK, S(172), "%slast %d:%02d", more, secs / 60, secs % 60);
}

static void hunt(void) {
    if (!ncar) {
        no_carriers();
        while (!leave) {
            if (service_host()) return;
            action_t a = next_action();
            common_action(&a);
            hw_sleep_ms(10);
        }
        return;
    }
    if (cur >= ncar) cur = 0;
    th_carrier_t *c = &carriers[cur];
    hist_n = 0;
    hunt_static();
    /* Start from the gain the noise floor was measured at. */
    if (scan_gain) rx.gain = scan_gain;
    th_radio_set_gain(rx.gain);
    float noise = th_floor(&rx, c->mhz), gain_ofs = 0, ema = NAN, peak_level = -99, sum = 0;
    int nsum = 0, pcis[8], npcis = 0, last_pci = c->pci;
    if (c->pci >= 0) pcis[npcis++] = c->pci;
    bool tdd = c->tdd;
    float snr = c->pci >= 0 ? c->snr_db : -99;
    int64_t last_cell = hw_us(), column = hw_us();
    th_cell_t candidate[6];     /* new IDs, each waiting for a second sighting */
    for (int k = 0; k < 6; k++) candidate[k].pci = -1;
    th_cell_t heard = {.pci = -1};
    unsigned turn = 0, ncandidate = 0;
    while (!leave) {
        if (service_host()) hunt_static();
        if (leave) return;
        action_t a = next_action();
        if (common_action(&a)) return;
        int step = 0;
        if (a.type == ACT_NEXT || a.type == ACT_TAB) step = 1;     /* HUNT again: next */
        if (a.type == ACT_BODY) step = a.x < UI_W / 2 ? ncar - 1 : 1;
        if (step && ncar > 1) {
            cur = (cur + step) % ncar;
            return;
        }
        hw_sleep_ms(1);

        th_level_t lv;
        th_cell_t cell;
        bool found;
        /* No ID for a while: the crystal may have drifted, so look wider. */
        turn++;
        bool wide = hw_us() - last_cell > 5000000 && (turn & 1);
        /* Listen when the cell's next sync signals are due; every third time,
         * look through the rest of the 5 ms for other cells. Behind the 5.0"
         * display that costs several frames, so do it less often. */
        if (heard.pci >= 0 && (HW_QUIET ? turn % 4 == 0 : turn % 3 != 0)) th_aim_at(&heard);
        else th_radio_aim((int)(turn * 800 % 5000), false);
        if (!(wide ? th_measure_wide(c->mhz, &rx, &lv, &cell, &found) : th_measure(c->mhz, &rx, 0, &lv, &cell, &found)))
            continue;
        float level = lv.power_db + gain_ofs - noise;

        /* Auto-range: step the gain to keep the ADC out of clipping and away
         * from the bottom, and carry the level across the change. */
        int new_gain = rx.gain;
        if (lv.peak >= 480 && rx.gain >= 6) new_gain = rx.gain - 6;
        else if (lv.peak < 60 && rx.gain + 6 <= th_radio_gain_max()) new_gain = rx.gain + 6;
        if (new_gain != rx.gain) {
            float before = isnan(ema) ? level : ema;
            rx.gain = new_gain;
            th_radio_set_gain(rx.gain);
            th_level_t l2;
            bool f2;
            if (th_measure(c->mhz, &rx, 0, &l2, NULL, &f2)) {
                gain_ofs = before - (l2.power_db - noise);
                level = before;
            }
        }
        ema = isnan(ema) ? level : 0.7f * ema + 0.3f * level;

        /* A new cell ID counts once two snapshots agree on it. */
        int64_t now = hw_us();
        if (found) {
            bool known = false;
            for (int k = 0; k < npcis; k++) known |= pcis[k] == cell.pci;
            if (!known) {
                bool again = false;
                for (int k = 0; k < 6 && !again; k++)
                    again = candidate[k].pci >= 0 && now - candidate[k].time_us < 20000000 &&
                            th_same_cell(&candidate[k], &cell, c->mhz);
                if (again) {
                    if (npcis < 8) pcis[npcis++] = cell.pci;
                } else {
                    candidate[ncandidate++ % 6] = cell;
                    if (heard.pci < 0) heard = cell;    /* aim at it, to see it again */
                    found = false;
                }
            }
        }
        if (found) {
            /* Follow the crystal as the board warms up. */
            float ppb = cell.cfo_hz * 1000.0f / c->mhz;
            rx.xtal_ppb = wide || !rx.xtal_known ? ppb : rx.xtal_ppb + 0.2f * (ppb - rx.xtal_ppb);
            rx.xtal_known = true;
            heard = cell;
            last_pci = c->pci = cell.pci;
            snr = c->snr_db = cell.snr_db;
            tdd = c->tdd = cell.tdd;
            last_cell = now;
        }
        c->level_db = ema;
        if (ema > peak_level) peak_level = ema;
        sum += ema;
        nsum++;
        if (now - column >= HIST_MS * 1000) {
            column = now;
            if (hist_n == HIST) memmove(hist, hist + 1, sizeof(float) * (HIST - 1));
            else hist_n++;
            hist[hist_n - 1] = sum / nsum;
            sum = 0;
            nsum = 0;
            hunt_graph();
        }
        hunt_draw(ema, peak_level, last_pci, snr, npcis, tdd, (int)((now - last_cell) / 1000000));
        logf_line("{\"t\":%lld,\"mhz\":%.1f,\"level_db\":%.1f,\"power_db\":%.1f,\"gain\":%d,\"peak\":%d,"
                  "\"pci\":%d,\"metric\":%.2f,\"snr_db\":%.1f,\"cfo_hz\":%.0f}",
                  (long long)(now / 1000), c->mhz, ema, lv.power_db, rx.gain, lv.peak, found ? cell.pci : -1,
                  found ? cell.metric : 0, found ? cell.snr_db : 0, found ? cell.cfo_hz : 0);
    }
}

/* --- list ------------------------------------------------------------------- */
#define ROW_H S(29)

static void list(void) {
    if (!ncar) { hunt(); return; }
    static float live[TH_MAX_CARRIERS];
    int rows = (BODY_END - BODY_Y) / ROW_H, page = cur / rows, pages = (ncar + rows - 1) / rows, next = 0;
    for (int i = 0; i < ncar; i++) live[i] = carriers[i].level_db;
    /* One gain for all, the one the floor was measured at, so levels compare. */
    if (scan_gain) rx.gain = scan_gain;
    th_radio_set_gain(rx.gain);
    bool redraw = true;
    while (!leave) {
        if (service_host()) redraw = true;
        if (leave) return;
        action_t a = next_action();
        if (common_action(&a)) return;
        if (a.type == ACT_NEXT) { go(SCR_HUNT); return; }
        if (a.type == ACT_TAB && pages > 1) {
            page = (page + 1) % pages;
            redraw = true;
        }
        if (a.type == ACT_BODY && a.y >= BODY_Y) {
            int i = page * rows + (a.y - BODY_Y) / ROW_H;
            if ((a.y - BODY_Y) / ROW_H < rows && i < ncar) {
                cur = i;
                go(SCR_HUNT);
                return;
            }
        }
        if (redraw) {
            char more[48] = "tap one to hunt";
            if (pages > 1) snprintf(more, sizeof(more), "page %d/%d (LIST)", page + 1, pages);
            header(C_GREEN, "%d CARRIER%s   %s", ncar, ncar == 1 ? "" : "S", more);
            clear_body();
            tabs();
        }
        hw_sleep_ms(1);
        /* Re-measure one carrier per pass. */
        int i = next % ncar;
        next++;
        th_level_t lv;
        bool f;
        if (th_measure(carriers[i].mhz, &rx, 0, &lv, NULL, &f)) {
            live[i] = 0.6f * live[i] + 0.4f * (lv.power_db - th_floor(&rx, carriers[i].mhz));
            carriers[i].level_db = live[i];
            logf_line("{\"t\":%lld,\"mhz\":%.1f,\"level_db\":%.1f,\"power_db\":%.1f,\"gain\":%d,\"peak\":%d,\"pci\":-1}",
                      (long long)(hw_us() / 1000), carriers[i].mhz, live[i], lv.power_db, rx.gain, lv.peak);
        }
        for (int k = page * rows; k < ncar && k < (page + 1) * rows; k++) {
            if (!redraw && k != i) continue;
            int y = BODY_Y + (k - page * rows) * ROW_H, ty = y + (ROW_H - ui_font_h(FONT_SMALL)) / 2;
            th_carrier_t *c = &carriers[k];
            if (redraw) {
                char id[16] = "---";
                if (c->pci >= 0) snprintf(id, sizeof(id), "%d", c->pci);
                ui_text(S(4), ty, FONT_SMALL, C_WHITE, C_BLACK, S(160), "%6.1f %-5s ID %s", c->mhz, c->band, id);
                ui_fill(0, y + ROW_H - 1, UI_W, 1, C_PANEL);
            }
            ui_text(S(168), ty, FONT_SMALL, level_color(live[k]), C_BLACK, S(28), "%+.0f", live[k]);
            meter(S(200), y + S(8), UI_W - S(200) - 6, S(13), live[k], 0);
        }
        redraw = false;
    }
}

/* --- bands ------------------------------------------------------------------ */
static void bands(void) {
    header(C_GREEN, "LAST SWEEP   green: LTE cell");
    clear_body();
    tabs();
    band_strips(BODY_Y, BODY_END, -1, true);
    while (!leave) {
        if (service_host()) return;     /* comes straight back and redraws */
        action_t a = next_action();
        if (common_action(&a)) return;
        if (a.type == ACT_NEXT) { go(SCR_HUNT); return; }
        if (a.type == ACT_BODY && a.y >= BODY_Y) {
            int b = (a.y - BODY_Y) / ((BODY_END - BODY_Y) / th_pano_bands());
            th_pano_t p;
            if (b < th_pano_bands() && th_pano(b, &p)) {
                float mhz = p.start_mhz + (float)(a.x - 6) * (p.end_mhz - p.start_mhz) / (UI_W - 12);
                int best = -1;
                for (int i = 0; i < ncar; i++)
                    if (carriers[i].mhz >= p.start_mhz && carriers[i].mhz <= p.end_mhz &&
                        (best < 0 || fabsf(carriers[i].mhz - mhz) < fabsf(carriers[best].mhz - mhz))) best = i;
                if (best >= 0) {        /* the nearest cell in that band */
                    cur = best;
                    go(SCR_HUNT);
                    return;
                }
            }
        }
        hw_sleep_ms(10);
    }
}

/* --- setup ------------------------------------------------------------------ */
static void setup(void) {
    enum { CALIBRATE, TURN, INVERT, SWAP, MIRROR };
    static const struct { int id; const char *name; } row[] = {
#if HW_TOUCH_CAL
        {CALIBRATE, "Calibrate touch"},
#endif
        {TURN, "Turn screen 180"},
#if HW_COLOR_OPTS
        {INVERT, "Invert colors"},
        {SWAP, "Swap red and blue"},
#endif
        {MIRROR, "Mirror the radio (I/Q)"},
    };
    enum { ROWS = sizeof(row) / sizeof(row[0]) };
    int rh = (BODY_END - BODY_Y - ui_font_h(FONT_SMALL)) / 5;
    bool redraw = true;
    while (!leave) {
        if (service_host()) redraw = true;
        action_t a = next_action();
        if (common_action(&a)) return;
        if (a.type == ACT_NEXT) { go(SCR_HUNT); return; }
        int r = a.type == ACT_BODY && a.y >= BODY_Y ? (a.y - BODY_Y) / rh : ROWS;
        if (r < ROWS) {
            switch (row[r].id) {
            case CALIBRATE: pending_cal = true; return;
            case TURN: cfg.panel.rotate180 ^= 1; break;
            case INVERT: cfg.panel.invert ^= 1; break;
            case SWAP: cfg.panel.swap_rb ^= 1; break;
            default: th_iq_flip = cfg.iq_flip ^= 1; break;
            }
            hw_panel_opts(&cfg.panel);
            cfg_save();
            redraw = true;
        }
        if (redraw) {
            header(C_GREEN, "SETUP");
            clear_body();
            const bool on[] = {false, cfg.panel.rotate180, cfg.panel.invert, cfg.panel.swap_rb, cfg.iq_flip};
            for (int i = 0; i < ROWS; i++) {
                int y = BODY_Y + i * rh, ty = y + (rh - ui_font_h(FONT_SMALL)) / 2;
                ui_text(S(6), ty, FONT_SMALL, C_WHITE, C_BLACK, 0, "%s", row[i].name);
                ui_text(X(280), ty, FONT_SMALL, C_AMBER, C_BLACK, 0, "%s",
                        row[i].id == CALIBRATE ? "tap" : on[row[i].id] ? "on" : "off");
                ui_fill(0, y + rh - 1, UI_W, 1, C_PANEL);
            }
            /* What to compare between boards, or to report. */
            ui_text(S(6), BODY_END - ui_font_h(FONT_SMALL), FONT_SMALL, C_DIM, C_BLACK, 0,
                    "v%s g%d/%d n%.0f %.0f %.0f %.0f %+.1fppm", CYD_VERSION, scan_gain, th_radio_gain_max(),
                    th_floor(&rx, 1960), th_floor(&rx, 2140), th_floor(&rx, 2355), th_floor(&rx, 2600),
                    rx.xtal_ppb / 1000);
            if (HW_QUIET)
                ui_text(S(6), BODY_END - 2 * ui_font_h(FONT_SMALL), FONT_SMALL, C_DIM, C_BLACK, 0,
                        "screen noise kept out of the radio: %.0f dB", screen_noise);
            tabs();
            redraw = false;
        }
        hw_sleep_ms(10);
    }
}

/* --- main ------------------------------------------------------------------- */
static void splash(void) {
    ui_fill(0, 0, UI_W, UI_H, C_BLACK);
    ui_text(S(14), S(50), FONT_MEDIUM, C_GREEN, C_BLACK, 0, "TOWER HUNTER");
    ui_text(S(14), S(82), FONT_SMALL, C_WHITE, C_BLACK, 0, "LTE cell finder, receive only");
    ui_text(S(14), S(102), FONT_SMALL, C_DIM, C_BLACK, 0, "CYD version " CYD_VERSION);
}

void tower_hunter_run(void (*stock)(char *line)) {
    stock_handler = stock;
    if (!hw_load("cyd", &cfg, sizeof(cfg)) || cfg.size != sizeof(cfg)) {
        memset(&cfg, 0, sizeof(cfg));
        cfg.size = sizeof(cfg);
    }
    if (!HW_TOUCH_CAL) {        /* already in screen pixels */
        memcpy(cfg.cal, (const float[6]){1, 0, 0, 0, 1, 0}, sizeof(cfg.cal));
        cfg.cal_ok = true;
    }
    th_iq_flip = cfg.iq_flip;
    hw_init(&cfg.panel);
    splash();
    th_dsp_init();
    xtal_load();
    rx.gain = start_gain = th_radio_gain_max() > 0 ? th_radio_gain_max() - 10 : 40;
    th_radio_set_bandwidth(12);
    th_radio_set_gain(rx.gain);
    hw_sleep_ms(2000);
    hw_event_t early;           /* a USB cable going in looks like the BOOT button */
    while (hw_event(&early)) {}
    if (!cfg.cal_ok) pending_cal = true;
    for (;;) {
        leave = false;
        if (pending_cal) {
            pending_cal = false;
            calibrate();
        }
        if (pending_hunt_mhz > 0) {
            cur = carrier_at(pending_hunt_mhz);
            pending_hunt_mhz = 0;
        }
        switch (screen) {
        case SCR_HUNT: hunt(); break;
        case SCR_LIST: list(); break;
        case SCR_BANDS: bands(); break;
        case SCR_SETUP: setup(); break;
        default: do_scan(); break;
        }
    }
}
