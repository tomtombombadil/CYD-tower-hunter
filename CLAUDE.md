# CYD Tower Hunter - notes for Claude

A port of jcpsimmons/tower-hunter (ESP32-C6) to ESP32 and ESP32-S3 CYD boards. README.md has the user-facing facts.

- CYD code: `firmware/main/tower/cyd/`. The C6 app (`th_app.c`, `th_ui.c`) is upstream's: leave it alone. `th_dsp.c` and `th_scan.c` are shared by both; keep the C6 behaviour (`host/test_scan.py`, `test_c_detector.py`).
- `cyd_app.c` and `cyd_ui.c` include only `cyd_hw.h`, no ESP-IDF, so `host/test_cyd_app.py` can run them on a PC. Keep it that way. Run it after every change and look at the pictures (`--shots DIR`), at all three screen sizes.
- Layouts are in 320-wide units through `S()` (sizes) and `X()` (columns); the 480 boards are 320 high, not 360, so heights are the tight side.
- RAM: the radio owns 64 KB during captures: 0x3ffe8000-0x3fff7fff on the ESP32, 0x3fcd0000-0x3fcdffff on the S3 (stock ESP-SDR reserves 192 KB there for its ring mode; the CYD builds drop that mode). `sram_guard.ld` fails the build if anything static lands there.
- Boards, names and flasher texts: `firmware/cyd-boards.json`, the single source for CI and the flasher. `"tested": false` until Tom has run this firmware on that board.
- Pins and panel settings come from Tom's CYD-GoldBoxGameEngine, where they are confirmed on hardware.
- 5.0" S3 board: the USB pins are the touch chip's I2C, so serial is UART0 only (`CYD_UART_ONLY`); its RGB panel has no controller, so no colour options.
  v0.2.0's picture jumped sideways badly on Tom's board (fed straight from PSRAM, resynced every frame from core 0). Since v0.2.1 core 1 only refills the panel's bounce buffers in internal RAM, and the code runs from PSRAM (`SPIRAM_XIP_FROM_PSRAM`). Keep the radio and app on core 0 and everything else off core 1; don't turn `LCD_RGB_RESTART_IN_VSYNC` back on.
- QEMU runs the ESP32 build's display, but doesn't model the S3's SPI2 or LCD_CAM: stub the display there.
- Tested on hardware by Tom: 3.5" ST7796 (2026-12-25, v0.1.0); 5.0" S3 (2026-12-25, v0.2.1: picture steady). The 3.5" found one more carrier and showed higher levels than the 5.0"; cause not known (display noise, the S3 receiver, or the board's antenna). The 4.0" S3, same chip with an SPI display, would separate them.
- Crystal: `rx.xtal_ppb` is only a starting point. 1.5 ppm of warming hid every cell when it was learned once and kept (Tom: 6 carriers, 5, then none; upstream has the same fault). Each scan measures it again, and `test_rescans` guards that. Nothing a scan ends with (gain, crystal) may make the next one worse.
- Levels: dB over the receiver's own noise, measured each scan in quiet spectrum around the bands and interpolated (`quiet[]` in th_scan.c), lowest of several readings. The scan first picks the gain that puts that noise at a fixed ADC level, so chips compare. v0.3.0 used a fixed gain and one noise spot: Tom's 5.0" read 7 dB low, then 25 to 30 dB low after a rescan. `test_levels` guards both. Setup's bottom line shows gain/max, the four bands' noise and the crystal.
- Cell IDs: two sightings must also be a whole number of 5 ms apart (`th_same_cell`). Captures are aimed (`th_radio_aim`): stepped through the 5 ms, then at a cell's next sync signals.
- 5.0" noise: Tom's boards side by side (v0.4.0, 2026-12-25): 5.0" `g54/82 n1 1 3 9 +4.9ppm`, 3.5" `g68/81 n1 -1 11 14 +9.9ppm`; the strongest carrier +12 against +26. Since v0.5.0 the 5.0" captures only in the vertical blanking (`cyd_wait_quiet`), and Setup shows how much screen noise that avoids.
- v0.5.0 on hardware (Tom): 5.0" found 12 (then the list's limit; 32 since v0.5.1), 3.5" found 10; levels still differ. Upstream was told of the shared faults in an issue Tom posted on 2026-12-25; if the author wants a pull request, Tom will ask for help with it.
- GPIO 0 (BOOT) is also pulled by the USB-serial chip as it connects: never act on it during start-up.
- The flasher skips 0x9000-0xffff so updates keep the settings; keep `settings_t` loadable across versions.
- Version: the `VERSION` file. Bump it with each firmware change that Tom will flash. Every push to main redeploys the flasher.
- ESP-IDF is pinned (`firmware/firmware-targets.json`, and `IDF_REF` in the workflow).
- I/Q order: ESP-SDR documents (I, -Q) for every chip. If a real board shows signals but never decodes a cell, try Setup > Mirror the radio; if that fixes it, make it the default.
