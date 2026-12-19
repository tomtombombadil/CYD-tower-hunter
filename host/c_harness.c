/* Runs the firmware's detector (firmware/main/tower/th_dsp.c) on a PC.
 * Usage: c_harness <capture.bin> [shift_hz] [cfo_span_hz]
 * capture.bin holds packed 32-bit words exactly as the C6 writes them. */
#include <stdio.h>
#include <stdlib.h>

#include "th_dsp.h"

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    static uint32_t raw[16384];
    int n = (int)fread(raw, 4, 16384, f);
    fclose(f);
    float shift = argc > 2 ? strtof(argv[2], 0) : 0;
    float span = argc > 3 ? strtof(argv[3], 0) : 100e3f;
    th_dsp_init();
    static th_cs16 y[TH_MAX_OUT];
    th_level_t lv;
    int m = th_decimate(raw, n, shift, y, &lv);
    th_cell_t c;
    bool ok = th_detect(y, m, 0, span, 0.25f, &c);
    printf("{\"found\":%s,\"pci\":%d,\"nid2\":%d,\"metric\":%.3f,\"sss_q\":%.3f,\"cfo\":%.0f,\"snr\":%.1f,"
           "\"sync_db\":%.1f,\"power_db\":%.1f,\"peak\":%d,\"pos\":%d}\n",
           ok ? "true" : "false", ok ? c.pci : -1, ok ? c.nid2 : -1, ok ? c.metric : 0, ok ? c.sss_quality : 0,
           ok ? c.cfo_hz : 0, ok ? c.snr_db : 0, ok ? c.sync_db : 0, lv.power_db, lv.peak, ok ? c.pos : -1);
    return 0;
}
