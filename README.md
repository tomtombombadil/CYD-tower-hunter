# CYD Tower Hunter

**Find LTE cell towers with a "Cheap Yellow Display" and nothing else.**

A port of [Tower Hunter](https://github.com/jcpsimmons/tower-hunter) from a 1.47" ESP32-C6 board to the common ESP32 and ESP32-S3 touch-screen boards (CYDs). It uses the chip's own Wi-Fi radio as a receiver, finds LTE carriers, reads each cell's ID, and shows a live signal meter you can walk around with.

| Hunt | List | Bands |
|---|---|---|
| ![Hunt screen](docs/img/hunt.png) | ![List screen](docs/img/list.png) | ![Bands screen](docs/img/bands.png) |

*These pictures come from the firmware running on simulated signals.*

> **Status:** runs on the 3.5" board and the 5.0" ESP32-S3 board. In a first side-by-side the 3.5" found one more carrier and showed higher levels than the 5.0". The other boards haven't been tried on hardware yet. Please [open an issue](https://github.com/tomtombombadil/CYD-tower-hunter/issues) with what you see.

## Install

**https://tomtombombadil.github.io/CYD-tower-hunter/** in Chrome or Edge on a computer: pick your board, click Install.

| Board (what's printed on the back) | Firmware |
|---|---|
| 2.8" ESP32-2432S028, single micro-USB (ILI9341) | `TTB-CYD-TowerHunter_2.8in_ILI9341_Resistive` |
| 2.8" ESP32-2432S028, micro-USB + USB-C (ST7789) | `TTB-CYD-TowerHunter_2.8in_ST7789_Resistive` |
| 3.2" ESP32-32E, 240x320 | `TTB-CYD-TowerHunter_3.2in_ST7789_Resistive` |
| 3.5" ESP32-32E, 320x480 | `TTB-CYD-TowerHunter_3.5in_ST7796_Resistive` |
| 4.0" ESP32-32E, 320x480 | `TTB-CYD-TowerHunter_4.0in_ST7796_Resistive` |
| 4.0" ESP32-**S3**, 480x320 capacitive touch (FNK0104, ST7796 model) | `TTB-CYD-TowerHunter_4.0in_ST7796_Capacitive_ESP32-S3` |
| 5.0" ESP32-**S3**, 800x480 capacitive touch (FNK0115Q, Hosyond) | `TTB-CYD-TowerHunter_5.0in_Capacitive_ESP32-S3` |

The ESP32-C5 board is a poor fit: its radio only tunes down to about 2200 MHz, which misses the main US LTE bands here (2/25 and 4/66).

Updating from the installer page keeps your touch setup and settings, unless you tick its erase box. Flashing the single file by hand resets them.

To flash by hand, download the file from the installer page and use PowerShell (change `COM5` to your port, and `esp32` to `esp32s3` for the S3 boards):

```powershell
python -m venv esptool-venv
.\esptool-venv\Scripts\python.exe -m pip install esptool
.\esptool-venv\Scripts\python.exe -m esptool --chip esp32 --port COM5 write-flash 0x0 TTB-CYD-TowerHunter_2.8in_ST7789_Resistive.bin
```

## Use

On the first start, tap the four crosses to set up the touch screen (the ESP32-S3 boards skip this). Then it scans by itself.

| Screen | What it does |
|---|---|
| **HUNT** | One carrier: cell ID, level, signal-to-noise ratio, peak, and a graph of the last few minutes. Tap the left or right half for the previous or next carrier. |
| **LIST** | Every carrier found, measured in turn so you can compare them live. Tap one to hunt it. |
| **BANDS** | The last sweep drawn as a spectrum. Green marks confirmed cells. Tap a strip to hunt the nearest one. |
| **SCAN** | Sweeps again. **HUNT NOW** stops early and uses what it has found. |
| **SETUP** | Touch calibration, screen rotation and colors. |

The **BOOT** button works without the touch screen: tap for the next carrier, hold to rescan, hold for five seconds to redo the touch setup.

### What differs from the ESP32-C6 version

- A 320x240, 480x320 or 800x480 touch screen instead of 320x172 with one button.
- New List, Bands and Setup screens, and a graph that covers minutes instead of seconds.
- The radio reaches lower: about 1850 MHz instead of 1950 in ESP-SDR's measurements, so it can cover all of band 2/25.
- The detector is the same code.

### Check it against your phone

The cell ID is the LTE **PCI** (0 to 503). An Android app that shows cell details, such as Network Cell Info Lite, lists the PCI and band your phone is using, and its neighbors. The same number on the same band in both means Tower Hunter is reading real towers. A PCI that your phone doesn't list isn't wrong: phones mostly report their own carrier's cells.

The app also guards against false IDs: a cell counts only after two separate snapshots agree on the same ID and frequency.

Repeated scans in one place should find the same carriers. A weak one at the edge of reception can still come and go.

### Limits

- Levels are dB above the board's own noise, not dBm. Two boards side by side should read within a few dB; a steady difference is a real one in the antenna or receiver.
- It can't reach the low bands (600, 700, 850 MHz). In the US it sees mostly bands 4/66 and 2/25.
- 5G-only carriers show up in Bands but don't decode.
- The antenna is made for 2.4 GHz Wi-Fi, so expect the best results at a window or outside.
- Cell IDs and frequencies together can give away roughly where you are. Think before posting a screenshot.

It reads the public sync signals every tower broadcasts. It never joins the network and can't read calls, texts or data. The Wi-Fi hardware can transmit briefly during its own [calibration](firmware/docs/rx-controls.md#receive-calibration).

## Log to a PC

The board prints one JSON line per reading at 921600 baud. In PowerShell, from this repo's `host` folder:

```powershell
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements.txt
.\.venv\Scripts\python.exe th_log.py log --out drive.jsonl    # record
.\.venv\Scripts\python.exe th_log.py plot drive.jsonl         # chart it
.\.venv\Scripts\python.exe th_log.py hunt 2132.5              # tune to one carrier
```

Stock [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) commands also work and pause the app until you tap the screen. If the touch setup went wrong, send `TH CAL`.

## Build

GitHub Actions builds every push. To build on Windows, install [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) at commit `25fe69f9`, clone this repo with `--recursive`, and in an ESP-IDF PowerShell:

```powershell
cd firmware
idf.py -B build-cyd "-DIDF_TARGET=esp32" "-DCYD_BOARD=28_ST7789" "-DSDKCONFIG=build-cyd/sdkconfig" "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults.esp32;sdkconfig.defaults.cyd" build
idf.py -B build-cyd "-DSDKCONFIG=build-cyd/sdkconfig" -p COM5 flash
```

`CYD_BOARD` is a `build` name from [cyd-boards.json](firmware/cyd-boards.json). For the S3 boards use `esp32s3` in place of both `esp32`s, and for the 5.0" add `;sdkconfig.defaults.cyd50` to the defaults. The CYD code is in `firmware/main/tower/cyd`: `cyd_app.c` (screens), `cyd_ui.c` (drawing), `cyd_lcd.c` and `cyd_touch.c` (drivers), `cyd_hw.c` (buttons, storage, serial), `cyd_board.h` (pins). `host/test_cyd_app.py` runs the whole app against synthetic towers and can save a picture of each screen.

The original ESP32-C6 version still builds from this repo; see [its README](docs/ESP32-C6.md).

## Credits and license

- [Tower Hunter](https://github.com/jcpsimmons/tower-hunter) by jcpsimmons: the LTE detector, the scanner and the idea.
- [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) by ESPARGOS: the raw radio capture.
- [LovyanGFX](https://github.com/lovyan03/LovyanGFX): the display start-up values.
- [esp-dsp](https://github.com/espressif/esp-dsp) by Espressif, and the DejaVu fonts.

Licensed **GPL-3.0-or-later**, like the projects it is built on.
