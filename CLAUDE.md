# CYD Tower Hunter - notes for Claude

A port of jcpsimmons/tower-hunter (ESP32-C6) to original-ESP32 CYD boards. README.md has the user-facing facts.

- CYD code: `firmware/main/tower/cyd/`. The C6 app (`th_app.c`, `th_ui.c`) is upstream's: leave it alone. `th_dsp.c` and `th_scan.c` are shared by both; keep the C6 behaviour (`host/test_scan.py`, `test_c_detector.py`).
- `cyd_app.c` and `cyd_ui.c` include only `cyd_hw.h`, no ESP-IDF, so `host/test_cyd_app.py` can run them on a PC. Keep it that way. Run it after every change and look at the pictures (`--shots DIR`), at both screen sizes.
- Layouts are in 320-wide units through `S()`; the 480 boards are 320 high, not 360, so heights are the tight side.
- RAM: the radio owns 0x3ffe8000-0x3fff7fff (64 KB) during captures. `sram_guard.ld` fails the build if anything static lands there.
- Boards, names and flasher texts: `firmware/cyd-boards.json`, the single source for CI and the flasher. `"tested": false` until Tom has run this firmware on that board.
- Pins and panel settings come from Tom's CYD-GoldBoxGameEngine, where they are confirmed on hardware.
- Version: the `VERSION` file. Bump it with each firmware change that Tom will flash. Every push to main redeploys the flasher.
- ESP-IDF is pinned (`firmware/firmware-targets.json`, and `IDF_REF` in the workflow).
- I/Q order: ESP-SDR documents (I, -Q) for every chip. If a real board shows signals but never decodes a cell, try Setup > Mirror the radio; if that fixes it, make it the default.
