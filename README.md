# Tower Hunter

**A handheld LTE cell-tower finder made from a ~$10 ESP32-C6 board. It has no SDR chip and no modem; the Wi-Fi radio does the listening.**

It sweeps the LTE downlink bands, finds the carriers around you, decodes each tower's Physical Cell ID (PCI), then locks onto one and shows its signal as a live meter, like a Geiger counter. Walk or drive and watch the bar climb as you get closer to the tower.

**Receive only.** Nothing in this firmware transmits. It reads the same public sync signals every phone reads before it connects. It can't see calls, texts, or data, and doesn't try to.

```
┌──────────────────────────────────────┐
│ HUNT 1/4  B4/66  2132.5 MHz          │
│ PCI          LEVEL                   │
│ 214          +38 dB                  │
│              SNR 17 dB   PEAK +41    │
│ ██████████████████████░░░░░░░░░|░░░  │
│ ▁▁▂▂▃▃▃▄▅▅▆▆▇▇▇█▇█                   │
│  tap: next carrier   hold: rescan    │
└──────────────────────────────────────┘
```

## Status

The detector passes its tests on synthetic LTE (correct PCI in 20/20 bursts at 10 dB SNR, 19/20 at 0 dB, no false hits on noise). The firmware builds for the ESP32-C6. **On-air testing on real towers is in progress**: expect rough edges in the sweep and the screen layout until that's done.

## Hardware

- **Waveshare ESP32-C6-LCD-1.47** (ESP32-C6, 8 MB flash, 172x320 ST7789 screen). Other ESP32-C6 boards also work for receiving, but the screen pins are for this one.
- A USB-C cable. A power bank turns it into a handheld.
- Only the **BOOT** button is used: **tap** for the next carrier, **hold** to rescan. (RESET just reboots.)

## How it works

1. **The Wi-Fi radio as an SDR.** [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) found an undocumented debug path that lets the CPU read the raw I/Q samples behind the C6's Wi-Fi modem, and retunes the radio outside Wi-Fi channels. On the C6 that reaches about **1950 to 2850 MHz**, which covers the LTE downlink of bands 2/25 (top part), 4/66, 30 and 41. This firmware is a fork of ESP-SDR with an app on top.
2. **Snapshots.** The C6 grabs about 1 ms of radio at 16 million samples per second, 16 MHz wide.
3. **Sweep.** Snapshots every 10 MHz, turned into a spectrum, show where the LTE carriers sit: flat blocks 4.5, 9, 13.5 or 18 MHz wide.
4. **Sync signals.** Every LTE cell sends a **Primary Sync Signal** (PSS) and a **Secondary Sync Signal** (SSS) every 5 ms, in the middle 0.93 MHz of the carrier. The firmware mixes the carrier's centre down, filters it to 2 MS/s, and correlates against the three possible PSS sequences. That gives the cell's N_ID2, its timing and its frequency offset. Then it decodes the SSS next to it for N_ID1. **PCI = 3 x N_ID1 + N_ID2** (0 to 503).
5. **Crystal.** The board's crystal is a few ppm off, which at 2 GHz is tens of kHz. The first cell decoded calibrates it, and the value is saved to flash.
6. **Hunt.** One carrier, one snapshot after another: the level in dB over the receiver's noise floor (with automatic gain stepping that keeps the reading continuous), the PCI, and an SNR from the sync signal.

The detector is plain C (`firmware/main/tower/th_dsp.c`) with a readable Python twin (`host/lte_sync.py`). Both are tested on synthetic LTE signals.

| Stage | Where | What it finds |
|---|---|---|
| Sweep | `th_scan.c` | carrier blocks in a 62.5 kHz-resolution panorama |
| PSS search | `th_dsp.c` | N_ID2, timing, frequency offset |
| SSS decode | `th_dsp.c` | N_ID1, so PCI; also FDD vs TDD spacing |
| Hunt | `th_app.c` | live level, PCI, SNR, peak hold, sparkline |

## Build and flash

You need [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) at the commit ESP-SDR pins (`firmware/firmware-targets.json`, currently `25fe69f9`).

```sh
git clone --recursive https://github.com/jcpsimmons/tower-hunter
cd tower-hunter/firmware
idf.py -B build-c6 -DIDF_TARGET=esp32c6 -DSDKCONFIG=build-c6/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.esp32c6;sdkconfig.defaults.tower" build
idf.py -B build-c6 -p /dev/cu.usbmodemXXXX flash
```

It boots, sweeps (about a minute), then hunts the strongest carrier.

## Logging a drive

The board prints one JSON line per reading over USB:

```sh
cd host && python3 -m venv .venv && .venv/bin/pip install -r requirements.txt
.venv/bin/python th_log.py log --out drive.jsonl   # live meter in the terminal
.venv/bin/python th_log.py plot drive.jsonl        # chart of the level over time
.venv/bin/python th_log.py hunt 2132.5             # lock onto one carrier
```

Stock ESP-SDR serial commands still work, so the [browser viewer](https://espargos.net/espsdr/app/) can connect too. They pause the app until you tap the button or send `TH RESUME`. `host/capture.py` grabs raw snapshots for offline analysis.

## Limits

- **Levels are relative**, not calibrated dBm. Compare readings from the same board.
- The C6 can't reach the low bands (600/700/850 MHz) or band 3 (1800 MHz). In the US it sees mostly mid-band AWS (4/66) and PCS (2/25 top).
- It finds the **strongest** cell on a carrier per snapshot. Weaker neighbours show up as "+N more" over time.
- Band 41 in the US is now mostly 5G NR, which uses different sync signals. Those carriers show up in the sweep but don't decode.
- **Privacy:** a scan says where you are (PCIs plus frequencies narrow it to a few towers). Blur it before you post it.

## Tests

```sh
cd host
../.venv/bin/python test_lte_sync.py     # Python reference detector
../.venv/bin/python test_c_detector.py   # the firmware's C detector, built for your PC
```

## Credits and licence

- [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) by ESPARGOS (GPL-3.0): the radio capture this all stands on. `firmware/` is a fork of commit `3ab3b65`; its README is kept as `firmware/UPSTREAM-README.md`. Changes: the Tower Hunter app (`firmware/main/tower/`), a hook in `main/families/c5_c6_c61/receiver.c`, build options.
- Inspired by [NoModem](https://github.com/jonathanmuller/NoModem), which runs a whole LTE phone on an ESP32-S3.
- Font: DejaVu Sans Mono Bold, rendered to bitmaps by `host/make_font.py`.
- [esp-dsp](https://github.com/espressif/esp-dsp) (Apache-2.0) as a submodule.

Licensed **GPL-3.0-or-later**, like ESP-SDR.
