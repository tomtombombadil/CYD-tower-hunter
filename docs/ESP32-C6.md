> This is the original README, for the ESP32-C6 version by [jcpsimmons](https://github.com/jcpsimmons/tower-hunter). For the Cheap Yellow Display version see [the main README](../README.md).

# Tower Hunter (ESP32-C6)

**Tower Hunter uses the Wi-Fi radio on a $10 ESP32-C6 board to find LTE cells.**

The board scans for LTE carriers, decodes the Physical Cell ID (PCI) and shows you a live signal meter. Move it from your desk to a window and watch the level change.

It reads the public sync signals your phone uses to find a cell. It never joins the LTE network or reads calls, texts or data. The ESP32's Wi-Fi hardware can transmit during [radio calibration](../firmware/docs/rx-controls.md#receive-calibration).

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

## Use a Mac as the screen

If the LCD goes dark and the board still sends readings over USB, you can run the whole hunt from Terminal. You only need [Tower Hunter.command](../host/Tower%20Hunter.command) and the Perl that ships with macOS.

1. Connect a board running Tower Hunter with a USB-C **data** cable.
2. [Download the ZIP](https://github.com/jcpsimmons/tower-hunter/archive/refs/heads/master.zip), unzip it and double-click **host/Tower Hunter.command**. You can keep that file anywhere and use it offline.
3. Press **S** to scan. Allow about a minute. The Mac shows the scan as it happens, then the live meter, the last cell ID and how long ago the board heard it.

| Key | What it does |
|---|---|
| **S** | Scan again and load the carrier list on both screens |
| **N** | Tune to the next carrier in the Mac's list |
| **1** through **9** | Tune to a numbered row |
| **R** | Resume after another program put the board in host mode |
| **Q** | Close the display and leave the board running |

Opening the display picks up an existing hunt without restarting it. If you connected after a scan, press **S** to get the list. Tuning from the Mac leaves the board on one frequency. Press **S** before unplugging if you want to cycle through the full list with the BOOT button.

If Finder won't open the file, run it in Terminal from the unzipped folder. You can also run this from an existing clone of the repo.

```sh
/usr/bin/perl "host/Tower Hunter.command"
```

If the display stays on **Waiting for USB**, close other serial monitors and unplug any other ESP boards. To pick a port yourself, run `ls /dev/cu.usbmodem*` and use the name it prints in place of `/dev/cu.usbmodemXXXX`.

```sh
/usr/bin/perl "host/Tower Hunter.command" --port /dev/cu.usbmodemXXXX
```

## Status

The Waveshare ESP32-C6-LCD-1.47 picked up three LTE carriers at a window and decoded cell IDs repeatedly. The Mac display ran the scan over USB. The meter updates between decodes because a short snapshot can miss the sync signals.

## Hardware

- **Waveshare ESP32-C6-LCD-1.47** (ESP32-C6, 8 MB flash, 172x320 ST7789 screen). Other ESP32-C6 boards also work for receiving, but the screen pins are for this one.
- A USB-C cable. A power bank turns it into a handheld.
- Tap **BOOT** for the next carrier or hold it to rescan. RESET reboots the board.

## How it works

1. **The Wi-Fi radio as an SDR.** [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) found an undocumented debug path that lets the CPU read the raw I/Q samples behind the C6's Wi-Fi modem, and retunes the radio outside Wi-Fi channels. On the C6 that reaches about **1950 to 2850 MHz**, which covers the LTE downlink of bands 2/25 (top part), 4/66, 30 and 41. This firmware is a fork of ESP-SDR with an app on top.
2. **Snapshots.** The C6 grabs about 1 ms of radio at 16 million samples per second, 16 MHz wide.
3. **Sweep.** The board takes snapshots every 10 MHz. LTE carriers show up in the spectrum as flat blocks 4.5, 9, 13.5 or 18 MHz wide.
4. **Sync signals.** Every LTE cell sends a **Primary Sync Signal** (PSS) and a **Secondary Sync Signal** (SSS) every 5 ms, in the middle 0.93 MHz of the carrier. The firmware mixes the carrier's centre down, filters it to 2 MS/s, and correlates against the three possible PSS sequences. That gives the cell's N_ID2, its timing and its frequency offset. Then it decodes the SSS next to it for N_ID1. **PCI = 3 x N_ID1 + N_ID2** (0 to 503).
5. **Crystal.** The board's crystal is a few ppm off, which at 2 GHz is tens of kHz. The first cell decoded calibrates it, and the value is saved to flash.
6. **Hunt.** The board stays on one carrier and measures the level in dB above the receiver's noise floor. When it catches a sync signal, it reports the PCI and signal-to-noise ratio (SNR).

The detector is plain C (`firmware/main/tower/th_dsp.c`) with a readable Python twin (`host/lte_sync.py`). Both are tested on synthetic LTE signals.

| Stage | Where | What it finds |
|---|---|---|
| Sweep | `th_scan.c` | carrier blocks in a 62.5 kHz-resolution panorama |
| PSS search | `th_dsp.c` | N_ID2, timing, frequency offset |
| SSS decode | `th_dsp.c` | N_ID1, PCI and FDD vs TDD spacing |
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

The board prints one JSON line per reading over USB. Quit the Mac display before starting the logger.

```sh
cd host && python3 -m venv .venv && .venv/bin/pip install -r requirements.txt
.venv/bin/python th_log.py log --out drive.jsonl   # live meter in the terminal
.venv/bin/python th_log.py plot drive.jsonl        # chart of the level over time
.venv/bin/python th_log.py hunt 2132.5             # lock onto one carrier
```

Stock ESP-SDR serial commands still work, so the [browser viewer](https://espargos.net/espsdr/app/) can connect too. They pause the app until you tap the button or send `TH RESUME`. `host/capture.py` grabs raw snapshots for offline analysis.

## Limits

- **Levels are relative** to the receiver's noise floor. Compare readings from the same board.
- The C6 can't reach the low bands (600/700/850 MHz) or band 3 (1800 MHz). In the US it sees mostly mid-band AWS (4/66) and PCS (2/25 top).
- It finds the **strongest** cell on a carrier per snapshot. Weaker neighbours show up as "+N more" over time.
- Band 41 in the US is now mostly 5G NR, which uses different sync signals. Those carriers show up in the sweep but don't decode.
- **Privacy.** Cell IDs and frequencies together can narrow down your location. Blur them before you post a scan.

## Tests

From the repository root, use the Python environment from the logging instructions above.

```sh
cd host
.venv/bin/python test_lte_sync.py     # Python reference detector
.venv/bin/python test_c_detector.py   # firmware detector built for the host
.venv/bin/python test_scan.py         # sweep and carrier confirmation
.venv/bin/python test_capture.py      # USB capture
.venv/bin/python test_mac_monitor.py  # simulated USB board and keyboard on macOS
```

## Credits and licence

- [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) by ESPARGOS (GPL-3.0) handles the radio capture. `firmware/` is a fork of commit `3ab3b65`. It adds the Tower Hunter app (`firmware/main/tower/`), a hook in `main/families/c5_c6_c61/receiver.c` and build options. See [the original README](../firmware/UPSTREAM-README.md).
- Inspired by [NoModem](https://github.com/jonathanmuller/NoModem), which runs a whole LTE phone on an ESP32-S3.
- `host/make_font.py` renders DejaVu Sans Mono Bold to bitmaps.
- [esp-dsp](https://github.com/espressif/esp-dsp) (Apache-2.0) as a submodule.

Licensed **GPL-3.0-or-later**, like ESP-SDR.
