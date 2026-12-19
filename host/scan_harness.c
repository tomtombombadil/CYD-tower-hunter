/* Host-only radio for the real scanner. Include the source to check that the
 * sweep actually wrote each panorama bin, including at the ends of bands. */
#include "th_scan.c"

typedef void (*fill_fn)(unsigned lo, unsigned count, uint32_t *raw);
static fill_fn fill;

bool th_radio_capture(unsigned lo, unsigned count, uint32_t **out) {
    static uint32_t raw[16380];
    if (count > sizeof(raw) / sizeof(raw[0])) abort();
    fill(lo, count, raw);
    *out = raw;
    return true;
}

void th_radio_set_gain(int gain) { (void)gain; }
int th_radio_gain_max(void) { return 79; }
void th_radio_set_bandwidth(unsigned mhz) { (void)mhz; }

int run_scan(fill_fn radio, int *holes, int *pci, float *mhz, int *calibrated) {
    fill = radio;
    th_dsp_init();
    if (!fft_ready) fft_init();
    int bins = 0;
    for (int b = 0; b < NBANDS; b++) bins += (bands[b].end - bands[b].start) * 16;
    if (bins > PANO_BINS) return -1;
    for (int i = 0; i < bins; i++) pano[i] = INT16_MIN;

    th_rx_state_t rx = {.gain = 69};
    th_carrier_t found[TH_MAX_CARRIERS] = {0};
    int count = th_scan(&rx, found, NULL, NULL, NULL);
    *holes = 0;
    /* The fixture has broadband noise in every bin, even on empty channels. */
    for (int i = 0; i < bins; i++) *holes += pano[i] <= 0;
    *pci = found[0].pci;
    *mhz = found[0].mhz;
    *calibrated = rx.xtal_known;
    return count;
}
