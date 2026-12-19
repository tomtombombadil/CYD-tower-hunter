/* Tower Hunter: a handheld LTE cell-tower finder on an ESP32-C6.
 *
 * SCAN  sweeps the LTE downlink bands, finds carriers, decodes their cell IDs.
 * HUNT  locks onto one carrier and shows its level like a Geiger counter,
 *       so you can walk or drive toward the tower.
 * BOOT button: tap = next carrier, hold = rescan.
 *
 * Receive only. Nothing in this app transmits.
 */
#include "th_app.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "burst_serial.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "th_dsp.h"
#include "th_scan.h"
#include "th_ui.h"

#define PIN_BOOT 9
#define HOLD_MS 700
#define HIST 154

typedef enum { EV_NONE, EV_TAP, EV_HOLD } ev_t;
static QueueHandle_t events;

static void button_task(void *arg) {
    (void)arg;
    gpio_config_t io = {.pin_bit_mask = 1ULL << PIN_BOOT, .mode = GPIO_MODE_INPUT, .pull_up_en = 1};
    gpio_config(&io);
    int64_t down = 0;
    bool held = false;
    for (;;) {
        bool pressed = gpio_get_level(PIN_BOOT) == 0;
        int64_t now = esp_timer_get_time() / 1000;
        if (pressed && !down) { down = now; held = false; }
        if (pressed && down && !held && now - down >= HOLD_MS) {
            ev_t e = EV_HOLD;
            xQueueSend(events, &e, 0);
            held = true;
        }
        if (!pressed && down) {
            if (!held && now - down >= 30) {
                ev_t e = EV_TAP;
                xQueueSend(events, &e, 0);
            }
            down = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static ev_t next_event(void) {
    ev_t e = EV_NONE;
    xQueueReceive(events, &e, 0);
    return e;
}

/* JSON lines on USB for logging a drive; never blocks without a host. */
static bool host_paused;
static void logf_line(const char *fmt, ...) {
    if (host_paused) return;
    char s[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof(s) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(s) - 2) n = sizeof(s) - 2;
    s[n++] = '\n';
    /* The USB FIFO takes 64 bytes at a time: keep feeding it for a few ms so
     * lines arrive whole when a host is reading, and give up fast if not. */
    int64_t deadline = esp_timer_get_time() + 20000;
    size_t done = 0;
    while (done < (size_t)n && esp_timer_get_time() < deadline)
        done += burst_serial_try_send(s + done, n - done);
}

/* --- state --------------------------------------------------------------- */
static th_rx_state_t rx;
static th_carrier_t carriers[TH_MAX_CARRIERS];
static int ncar, cur;
static void (*stock_handler)(char *line);
static char line[160];

static void xtal_load(void) {
    nvs_handle_t h;
    if (nvs_open("tower", NVS_READONLY, &h) == ESP_OK) {
        int32_t v;
        if (nvs_get_i32(h, "xtal_ppb", &v) == ESP_OK && v >= -24000 && v <= 24000) {
            rx.xtal_ppb = (float)v;
            rx.xtal_known = true;
        }
        nvs_close(h);
    }
}
static void xtal_save(void) {
    nvs_handle_t h;
    if (nvs_open("tower", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, "xtal_ppb", (int32_t)lrintf(rx.xtal_ppb));
        nvs_commit(h);
        nvs_close(h);
    }
}

/* Serial: "TH ..." commands are ours; anything else is a stock esp-sdr
 * command, which pauses the app so host tools own the radio. */
static float pending_hunt_mhz;
static bool pending_scan;
static void poll_serial(void) {
    while (burst_serial_poll_line(line, sizeof(line)) == 1) {
        float f;
        if (!strcmp(line, "TH RESUME")) {
            host_paused = false;
        } else if (!strcmp(line, "TH SCAN")) {
            host_paused = false;
            pending_hunt_mhz = 0;
            pending_scan = true;
        } else if (sscanf(line, "TH HUNT %f", &f) == 1 && isfinite(f) && f >= 100 && f <= 5997) {
            host_paused = false;
            pending_scan = false;
            pending_hunt_mhz = f;
        } else {
            host_paused = true;
            stock_handler(line);
        }
    }
}

/* Keep the app from retuning between a host's FREQ and CAP20 commands,
 * even during a scan. Restore the app's analogue settings on handoff. */
static bool service_host(void) {
    poll_serial();
    if (!host_paused) return false;
    ui_fill(0, 0, UI_W, 18, C_AMBER);
    ui_text(4, 0, FONT_SMALL, C_BLACK, C_AMBER, 0, "HOST MODE (USB)  tap: resume");
    while (host_paused) {
        poll_serial();
        if (next_event() == EV_TAP) host_paused = false;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    th_radio_set_bandwidth(12);
    th_radio_set_gain(rx.gain);
    return true;
}

/* --- screens ------------------------------------------------------------- */
static void footer(const char *s) {
    ui_text(0, UI_H - 17, FONT_SMALL, C_DIM, C_BLACK, UI_W, "%s", s);
}

static void splash(void) {
    ui_fill(0, 0, UI_W, UI_H, C_BLACK);
    ui_text(10, 20, FONT_MEDIUM, C_GREEN, C_BLACK, 0, "TOWER HUNTER");
    ui_text(10, 52, FONT_SMALL, C_WHITE, C_BLACK, 0, "LTE cell finder, receive only");
    ui_text(10, 72, FONT_SMALL, C_DIM, C_BLACK, 0, "ESP32-C6 Wi-Fi radio as an SDR");
    footer(" tap: next carrier   hold: rescan");
}

static int scan_found;
static void scan_progress(const th_scan_progress_t *p, void *ctx) {
    (void)ctx;
    scan_found = p->found;
    static const char *last_phase;
    if (p->phase != last_phase) {
        ui_fill(0, 0, UI_W, UI_H - 18, C_BLACK);
        last_phase = p->phase;
    }
    ui_fill(0, 0, UI_W, 18, C_CYAN);
    ui_text(4, 0, FONT_SMALL, C_BLACK, C_CYAN, 0, "SCAN  %s  %d/%d", p->phase, p->step + 1, p->steps);
    ui_text(10, 34, FONT_MEDIUM, C_WHITE, C_BLACK, UI_W - 10, "%7.1f MHz", p->mhz);
    ui_text(10, 64, FONT_SMALL, C_DIM, C_BLACK, UI_W - 10, "%s  gain %d", th_band_name(p->mhz), rx.gain);
    if (!strcmp(p->phase, "verify"))
        ui_text(10, 84, FONT_SMALL, C_GREEN, C_BLACK, UI_W - 10, "carriers confirmed: %d", p->found);
    int w = p->steps ? (UI_W - 20) * (p->step + 1) / p->steps : 0;
    ui_fill(10, 110, w, 14, C_CYAN);
    ui_fill(10 + w, 110, UI_W - 20 - w, 14, C_BAR_BG);
    footer(scan_found ? " tap: hunt now    hold: cancel" : " hold: cancel");
    static int last_step = -1;
    static const char *last_logged;
    if (p->step != last_step || p->phase != last_logged) {
        last_step = p->step;
        last_logged = p->phase;
        logf_line("{\"event\":\"progress\",\"phase\":\"%s\",\"step\":%d,\"steps\":%d,\"mhz\":%.1f,\"gain\":%d,\"found\":%d}",
                  p->phase, p->step, p->steps, p->mhz, rx.gain, p->found);
    }
}

static bool scan_cancel(void *ctx) {
    (void)ctx;
    service_host();
    ev_t e = next_event();
    return e == EV_HOLD || (scan_found && e == EV_TAP) || pending_scan || pending_hunt_mhz > 0;
}

static void do_scan(void) {
    scan_found = 0;
    bool had_xtal = rx.xtal_known;
    logf_line("{\"event\":\"scan_start\"}");
    ncar = th_scan(&rx, carriers, scan_progress, scan_cancel, NULL);
    cur = 0;
    if (rx.xtal_known && !had_xtal) xtal_save();
    if (pending_scan || pending_hunt_mhz > 0) return;
    for (int i = 0; i < ncar; i++)
        logf_line("{\"event\":\"carrier\",\"mhz\":%.1f,\"band\":\"%s\",\"pci\":%d,\"pcis\":%d,\"tdd\":%d,"
                  "\"level_db\":%.1f,\"snr_db\":%.1f,\"width_mhz\":%.1f}",
                  carriers[i].mhz, carriers[i].band, carriers[i].pci, carriers[i].pcis_seen, carriers[i].tdd,
                  carriers[i].level_db, carriers[i].snr_db, carriers[i].width_mhz);
    logf_line("{\"event\":\"scan_done\",\"carriers\":%d,\"xtal_ppb\":%.0f,\"gain\":%d,\"floor_db\":%.1f}", ncar,
              rx.xtal_ppb, rx.gain, rx.floor_db);
    if (!ncar) {
        ui_fill(0, 0, UI_W, UI_H, C_BLACK);
        ui_text(10, 30, FONT_MEDIUM, C_AMBER, C_BLACK, 0, "No LTE found");
        ui_text(10, 64, FONT_SMALL, C_WHITE, C_BLACK, 0, "Try a window, or outside.");
        footer(" hold: rescan");
    }
}

/* --- hunt ------------------------------------------------------------------ */
static float *hist;
static int hist_n;
static float peak_level;

static uint16_t level_color(float l) {
    return l > 35 ? C_GREEN : l > 15 ? C_AMBER : C_RED;
}

static void hunt_static(void) {
    th_carrier_t *c = &carriers[cur];
    ui_fill(0, 0, UI_W, UI_H, C_BLACK);
    ui_fill(0, 0, UI_W, 18, C_GREEN);
    ui_text(4, 0, FONT_SMALL, C_BLACK, C_GREEN, 0, "HUNT %d/%d  %s  %.1f MHz", cur + 1, ncar, c->band, c->mhz);
    ui_text(6, 22, FONT_SMALL, C_DIM, C_BLACK, 0, "PCI");
    ui_text(124, 22, FONT_SMALL, C_DIM, C_BLACK, 0, "LEVEL");
    ui_text(124, 62, FONT_SMALL, C_DIM, C_BLACK, 0, "SNR");
    ui_text(220, 62, FONT_SMALL, C_DIM, C_BLACK, 0, "PEAK");
    footer(" tap: next carrier   hold: rescan");
    hist_n = 0;
    peak_level = -99;
}

static void hunt_draw(float level, int pci, float snr, int npci, bool tdd) {
    if (pci >= 0) ui_text(6, 38, FONT_BIG, C_WHITE, C_BLACK, 3 * ui_font_w(FONT_BIG), "%d", pci);
    else if (pci == -2) ui_text(6, 38, FONT_BIG, C_DIM, C_BLACK, 3 * ui_font_w(FONT_BIG), "---");
    if (npci > 1)
        ui_text(6, 92, FONT_SMALL, C_DIM, C_BLACK, 112, "+%d more %s", npci - 1, tdd ? "TDD" : "");
    else
        ui_text(6, 92, FONT_SMALL, C_DIM, C_BLACK, 112, "%s", tdd ? "TDD" : "");
    ui_text(124, 36, FONT_MEDIUM, level_color(level), C_BLACK, 190, "%+.0f dB", level);
    if (snr > -50) ui_text(124, 76, FONT_MEDIUM, C_WHITE, C_BLACK, 90, "%.0f dB", snr);
    else ui_text(124, 76, FONT_MEDIUM, C_DIM, C_BLACK, 90, "--");
    ui_text(220, 76, FONT_MEDIUM, C_CYAN, C_BLACK, 96, "%+.0f", peak_level);
    /* Meter: 0..60 dB over the noise floor, with a peak-hold tick. */
    int x0 = 6, w = UI_W - 12, y = 112, h = 14;
    float f = level / 60.0f;
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    int fw = (int)(f * w);
    ui_fill(x0, y, fw, h, level_color(level));
    ui_fill(x0 + fw, y, w - fw, h, C_BAR_BG);
    float pf = peak_level / 60.0f;
    pf = pf < 0 ? 0 : pf > 1 ? 1 : pf;
    ui_fill(x0 + (int)(pf * (w - 2)), y - 3, 2, h + 6, C_CYAN);
    /* Sparkline: newest on the right, 2 px per reading. */
    int sy = 130, sh = 24;
    for (int i = 0; i < hist_n; i++) {
        float v = hist[i] / 60.0f;
        v = v < 0 ? 0 : v > 1 ? 1 : v;
        int bh = 1 + (int)(v * (sh - 1));
        int x = 6 + (HIST - hist_n + i) * 2;
        ui_fill(x, sy, 2, sh - bh, C_BLACK);
        ui_fill(x, sy + sh - bh, 2, bh, level_color(hist[i]));
    }
}

static void hunt(void) {
    hunt_static();
    th_carrier_t *c = &carriers[cur];
    float gain_ofs = 0, ema = NAN;
    int last_pci = c->pci >= 0 ? c->pci : -2, pcis[8], npcis = 0;
    if (c->pci >= 0) pcis[npcis++] = c->pci;
    bool tdd = c->tdd;
    float snr = c->pci >= 0 ? c->snr_db : -99;
    int64_t last_cell = esp_timer_get_time();
    th_cell_t candidate = {.pci = -1};
    int64_t candidate_time = 0;
    for (;;) {
        if (service_host()) hunt_static();
        if (pending_scan || pending_hunt_mhz > 0) return;
        ev_t e = next_event();
        if (e == EV_HOLD) { pending_scan = true; return; }
        if (e == EV_TAP && ncar > 1) {
            cur = (cur + 1) % ncar;
            return;
        }

        th_level_t lv;
        th_cell_t cell;
        bool found;
        if (!th_measure(c->mhz, &rx, 0, &lv, &cell, &found)) continue;
        float level = lv.power_db + gain_ofs - rx.floor_db;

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
                gain_ofs = before - (l2.power_db - rx.floor_db);
                level = before;
            }
        }
        ema = isnan(ema) ? level : 0.7f * ema + 0.3f * level;

        int64_t now = esp_timer_get_time();
        if (found) {
            bool known = false;
            for (int k = 0; k < npcis; k++) known |= pcis[k] == cell.pci;
            if (!known) {
                if (candidate.pci == cell.pci && candidate.tdd == cell.tdd && now - candidate_time < 15000000 &&
                    fabsf(candidate.cfo_hz - cell.cfo_hz) <= 5500 &&
                    (candidate.sss_quality >= 0.40f || cell.sss_quality >= 0.40f)) {
                    if (npcis < 8) pcis[npcis++] = cell.pci;
                    if (!rx.xtal_known) {
                        rx.xtal_ppb = (candidate.cfo_hz + cell.cfo_hz) * 500.0f / c->mhz;
                        rx.xtal_known = true;
                    }
                } else {
                    candidate = cell;
                    candidate_time = now;
                    found = false;
                }
            }
        }
        if (found) {
            last_pci = cell.pci;
            snr = cell.snr_db;
            tdd = cell.tdd;
            last_cell = now;
        } else if (now - last_cell > 8000000) {
            last_pci = -2;
            snr = -99;
        }
        if (ema > peak_level) peak_level = ema;
        if (hist_n == HIST) memmove(hist, hist + 1, sizeof(float) * (HIST - 1));
        else hist_n++;
        hist[hist_n - 1] = ema;
        hunt_draw(ema, last_pci, snr, npcis, tdd);
        logf_line("{\"t\":%lld,\"mhz\":%.1f,\"level_db\":%.1f,\"power_db\":%.1f,\"gain\":%d,\"peak\":%d,"
                  "\"pci\":%d,\"metric\":%.2f,\"snr_db\":%.1f,\"cfo_hz\":%.0f}",
                  now / 1000, c->mhz, ema, lv.power_db, rx.gain, lv.peak, found ? cell.pci : -1,
                  found ? cell.metric : 0, found ? cell.snr_db : 0, found ? cell.cfo_hz : 0);
    }
}

void tower_hunter_run(void (*stock)(char *line)) {
    stock_handler = stock;
    events = xQueueCreate(8, sizeof(ev_t));
    xTaskCreate(button_task, "button", 2048, NULL, 5, NULL);
    hist = malloc(sizeof(float) * HIST);
    th_dsp_init();
    ui_init();
    splash();
    xtal_load();
    rx.gain = th_radio_gain_max() > 0 ? th_radio_gain_max() - 10 : 40;
    th_radio_set_bandwidth(12);
    th_radio_set_gain(rx.gain);
    vTaskDelay(pdMS_TO_TICKS(1200));
    pending_scan = true;
    for (;;) {
        service_host();
        if (pending_hunt_mhz > 0) {
            carriers[0] = (th_carrier_t){.mhz = pending_hunt_mhz, .band = th_band_name(pending_hunt_mhz), .pci = -1};
            ncar = 1;
            cur = 0;
            pending_hunt_mhz = 0;
        }
        if (pending_scan) {
            pending_scan = false;
            do_scan();
            if (pending_scan || pending_hunt_mhz > 0) continue;
        }
        if (ncar) {
            hunt();
        } else {
            if (next_event() == EV_HOLD) pending_scan = true;
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}
