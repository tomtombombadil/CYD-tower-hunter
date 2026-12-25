"""Runs the whole CYD app on a PC against four synthetic LTE cells.

A script of taps goes through a skewed, swapped-axis touch panel, so this
covers calibration, the scan, every screen, host mode and the settings.
  python test_cyd_app.py [--shots DIR]     # also saves a picture per step
"""
import argparse
import ctypes as ct
import json
import pathlib
import subprocess
import tempfile

import numpy as np
from PIL import Image
from scipy.signal import resample_poly

import synth

HERE = pathlib.Path(__file__).resolve().parent
TOWER = HERE.parent / "firmware" / "main" / "tower"
FILL = ct.CFUNCTYPE(None, ct.c_uint, ct.c_uint, ct.POINTER(ct.c_uint32))
INPUT = ct.CFUNCTYPE(ct.c_int, ct.POINTER(ct.c_int), ct.POINTER(ct.c_int))
TEXT = ct.CFUNCTYPE(None, ct.c_char_p)
CELLS = [(2132.5, 214, 60), (1975.0, 37, 34), (2165.0, 88, 22), (2355.0, 301, 14)]   # MHz, PCI, strength
CFO_PPM = 4.0
TAP, HOLD, TOUCH, LONG = 1, 2, 3, 4


class Radio:
    def __init__(self, flip=False):
        self.rng = np.random.default_rng(7)
        self.flip = flip
        self.scale = 1.0
        self.now = lambda: 0.0
        self.false_ids = []
        self.gain = lambda: 69      # the index the app chose; 1 dB a step here
        self.front_end = 0.0        # dB this board's receiver is hotter or colder
        self.splatter = None        # (from MHz, to MHz, chance, dB): Wi-Fi bursts
        self.frames = {p: resample_poly(synth.lte_frame(p, np.random.default_rng(p)), 25, 24) for _, p, _ in CELLS}

    def phase(self, pci, size):
        """Cells send their frames on time; the board's clock is off by CFO_PPM."""
        if self.false_ids:              # nothing real: any ID at any time
            return int(self.rng.integers(size))
        return int(round((self.now() * (1 + CFO_PPM * 1e-6) * 16e6 + pci * 12345) % size))

    def fill(self, lo, n, dest):
        r = self.rng
        x = 2.5 * (r.standard_normal(n) + 1j * r.standard_normal(n))        # noise
        if self.splatter and self.splatter[0] <= lo <= self.splatter[1] and r.random() < self.splatter[2]:
            x = x * 10 ** (self.splatter[3] / 20)
        t = np.arange(n) / 16
        for mhz, pci, amp in CELLS:
            df = mhz * (1 + CFO_PPM * 1e-6) - lo
            if abs(df) > 12.5:
                continue
            f = self.frames[pci] if not self.false_ids else self.false_ids[r.integers(len(self.false_ids))]
            s = np.fft.fft(f.take(np.arange(n) + self.phase(pci, len(f)), mode="wrap"))
            s[np.abs(np.fft.fftfreq(n) * 16 + df) >= 8] = 0
            x = x + self.scale * amp * np.fft.ifft(s) * np.exp(2j * np.pi * df * t)
        x = x * 10 ** ((self.gain() - 69 + self.front_end) / 20) + 25       # LO leak
        i = np.clip(np.rint(x.real), -512, 511).astype(np.int32)
        q = np.clip(np.rint(x.imag if self.flip else -x.imag), -512, 511).astype(np.int32)
        np.ctypeslib.as_array(dest, shape=(n,))[:] = (i & 1023) | ((q & 1023) << 10)


class Board:
    def __init__(self, build, shots, flip=False):
        self.tmp = tempfile.TemporaryDirectory()
        so = pathlib.Path(self.tmp.name) / "app.so"
        subprocess.check_call(
            ["cc", "-O2", "-g", "-ffp-contract=off", "-Wall", "-Wextra", "-shared", "-fPIC", "-DTH_CYD=1", '-DCYD_VERSION="test"',
             f"-DCYD_BOARD_{build}=1", "-I", str(TOWER), "-I", str(TOWER / "cyd"), str(HERE / "cyd_sim.c"),
             *[str(TOWER / f) for f in ("cyd/cyd_app.c", "cyd/cyd_ui.c", "th_dsp.c", "th_scan.c")], "-lm", "-o", str(so)])
        self.lib = ct.CDLL(str(so))
        self.radio = Radio(flip)
        self.radio.gain = lambda: ct.c_int.in_dll(self.lib, "sim_gain").value
        self.radio.now = self.now
        self.build, self.shots, self.log, self.n = build, shots, [], 0
        self.w = ct.c_int.in_dll(self.lib, "sim_w").value
        self.h = ct.c_int.in_dll(self.lib, "sim_h").value
        self.cal = ct.c_int.in_dll(self.lib, "sim_touch_cal").value         # resistive touch
        self.error = None

    def now(self):
        return ct.c_int64.in_dll(self.lib, "sim_us").value / 1e6

    def shot(self, name):
        fb = np.ctypeslib.as_array((ct.c_uint16 * (self.w * self.h)).in_dll(self.lib, "sim_fb")).reshape(self.h, self.w)
        rgb = np.dstack([(fb >> 11) << 3, ((fb >> 5) & 63) << 2, (fb & 31) << 3]).astype(np.uint8)
        if self.shots:
            self.shots.mkdir(parents=True, exist_ok=True)
            Image.fromarray(rgb).save(self.shots / f"{self.build}_{name}.png")
        return rgb

    def raw(self, x, y):
        """Raw readings of a panel with swapped, reversed and skewed axes.
        Capacitive panels report pixels."""
        if not self.cal:
            return int(x), int(y)
        return int(3700 - y * 3300 / self.h + x * 0.2), int(300 + x * 3400 / self.w - y * 0.1)

    def touch(self, x, y):
        """x, y as fractions of the screen."""
        return TOUCH, x * self.w, y * self.h

    def tab(self, i):
        return self.touch((i + 0.5) / 5, 0.95)

    def since(self, mark, key="level_db"):
        return [d for d in self.log[mark:] if isinstance(d, dict) and key in d]

    def run(self, script):
        gen, state = script(self), {"wait": 0.0}

        @FILL
        def fill(lo, n, dest):
            self.radio.fill(lo, n, dest)

        @INPUT
        def inp(px, py):
            if self.now() < state["wait"]:
                return 0
            try:
                step = next(gen)
            except StopIteration:
                return -1
            except Exception as e:      # an assertion in the script
                self.error = e
                return -1
            if isinstance(step, (int, float)):          # seconds to wait
                state["wait"] = self.now() + step
                return 0
            state["wait"] = self.now() + 0.2
            if step[0] == TOUCH:
                px[0], py[0] = self.raw(step[1], step[2])
            return step[0]

        @TEXT
        def text(s):
            s = s.decode().strip()
            self.log.append(json.loads(s) if s.startswith("{") else s)

        self.lib.sim_run(fill, inp, text)
        if self.error:
            raise self.error
        assert ct.c_int.in_dll(self.lib, "sim_bad_draws").value == 0, "drew outside the screen"


def full_tour(b):
    m = (24 * b.w // 320)
    yield 4
    for x, y in ((m, m), (b.w - m, m), (m, b.h - m), (b.w - m, b.h - m)) if b.cal else ():
        b.shot("calibrate")
        yield TOUCH, x, y
    yield 0.6
    b.shot("scan_sweep")
    while not any(isinstance(d, dict) and d.get("event") == "scan_done" for d in b.log):
        yield 1
        if b.log[-1].get("phase") == "verify" and b.log[-1]["found"] >= 2:
            b.shot("scan_verify")
    found = {d["mhz"]: d["pci"] for d in b.log if isinstance(d, dict) and d.get("event") == "carrier"}
    want = {mhz: pci for mhz, pci, _ in CELLS}
    for mhz, pci in found.items():
        near = min(want, key=lambda k: abs(k - mhz))
        assert abs(near - mhz) <= 0.11 and want[near] == pci, found
    assert len(found) == len(CELLS), found
    print("  scan found", found)
    yield 6
    b.shot("list")
    levels = {d["mhz"]: d["level_db"] for d in b.since(-20)}
    assert max(levels, key=levels.get) == 2132.5 and len(levels) == 4, levels

    yield b.touch(0.3, 0.13)                    # first row: the strongest
    mark = len(b.log)
    for i in range(60):                         # walk away and back
        b.radio.scale = 0.12 + 0.88 * abs(np.cos(i / 11))
        yield 1
    b.shot("hunt")
    heard = [d for d in b.since(mark) if d["pci"] >= 0]
    assert heard and all(d["pci"] == 214 for d in heard) and all(abs(d["mhz"] - 2132.5) < .11 for d in heard)
    lv = [d["level_db"] for d in b.since(mark)]
    assert max(lv) - min(lv) > 12, (min(lv), max(lv))
    print(f"  hunt: {len(heard)} of {len(lv)} readings had the cell ID, level {min(lv):.0f} to {max(lv):.0f} dB")
    b.radio.scale = 1.0

    first = b.log[-1]["mhz"]
    yield b.touch(0.9, 0.5)                     # right side: next
    yield 1
    second = b.log[-1]["mhz"]
    assert second != first
    yield b.touch(0.1, 0.5)                     # left side: back
    yield 1
    assert b.log[-1]["mhz"] == first
    yield TAP, 0, 0                             # BOOT button: next
    yield 1
    assert b.log[-1]["mhz"] == second

    yield b.tab(2)
    yield 0.5
    b.shot("bands")
    yield b.touch(0.5, 0.35)                    # B2/25 strip: its only cell
    yield 1
    assert abs(b.log[-1]["mhz"] - 1975) < 0.11, b.log[-1]

    b.lib.sim_serial(b"FREQ 2442")              # a PC takes the radio
    yield 1
    b.shot("host")
    assert "FREQ 2442" in b.log[-1] and len(b.log) and b.log[-2] == "STOCK"
    n = len(b.log)
    yield 2
    assert len(b.log) == n, "the app must stay quiet in host mode"
    b.lib.sim_serial(b"TH RESUME")
    yield 1
    assert len(b.log) > n
    b.lib.sim_serial(b"TH HUNT 2165.0")
    yield 1
    assert b.log[-1]["mhz"] == 2165.0

    yield b.tab(4)
    yield 0.5
    b.shot("setup")
    row = 1 if b.cal else 0
    yield b.touch(0.5, 0.1 + (row + 0.5) * 0.127)   # turn the screen
    yield 0.5
    assert b.raw_turned()
    # The panel is glued to the glass: the same spot now reads turned round.
    x, y = b.tab(1)[1:]
    yield TOUCH, b.w - 1 - x, b.h - 1 - y
    n = len(b.log)
    yield 3
    assert len({d["mhz"] for d in b.since(n)}) >= 4, "the LIST tab wasn't reached on the turned screen"

    yield HOLD, 0, 0                            # rescan, then cancel in the sweep
    yield 0.5
    n = len(b.log)
    yield HOLD, 0, 0
    yield 2
    done = [d for d in b.log[n:] if d.get("event") == "scan_done"]
    assert done and done[0]["carriers"] >= 4, "cancelling must keep the old list"


def raw_turned(self):
    return ct.c_bool.in_dll(self.lib, "sim_panel") is not None and bytes((ct.c_ubyte * 3).in_dll(self.lib, "sim_panel"))[2] == 1


Board.raw_turned = raw_turned


def no_signal(b):
    global CELLS
    keep, CELLS = CELLS, []
    try:
        yield 4
        if b.cal:
            yield TAP, 0, 0                     # skip calibration
        while not any(isinstance(d, dict) and d.get("event") == "scan_done" for d in b.log):
            yield 1
        yield 0.5
        b.shot("none")
        assert b.log[-1]["carriers"] == 0
    finally:
        CELLS = keep


def rescans(b, scans, change=lambda k: None):
    """A script that scans again and again; change(k) alters the world after scan k."""
    b.found = []

    def script(b):
        yield 4
        if b.cal:
            yield TAP, 0, 0
        for k in range(scans):
            n = len(b.log)
            done = []
            while not done:
                yield 1
                done = [d for d in b.log[n:] if isinstance(d, dict) and d.get("event") == "scan_done"]
            b.found.append(done[0]["carriers"])
            change(k)
            yield HOLD, 0, 0
    b.run(script)
    return b.found


def test_rescans():
    """The same towers must be found every time (Tom, 2026-12-25: 6, then 5, then none)."""
    global CFO_PPM, CELLS
    build = "28_ST7789"
    keep = CFO_PPM, CELLS

    def warm(k):
        global CFO_PPM
        CFO_PPM = keep[0] + 1.5 * (k + 1)
    try:
        got = rescans(Board(build, None), 5, warm)
        print("  crystal warming 1.5 ppm a scan:", got)
        assert got == [4] * 5, got

        def jump(k):
            global CFO_PPM
            CFO_PPM = -14.0 if k % 2 == 0 else 12.0
        CFO_PPM = 12.0
        got = rescans(Board(build, None), 4, jump)
        print("  saved crystal value badly wrong:", got)
        assert got == [4] * 4, got
        CFO_PPM = keep[0]

        b = Board(build, None)              # bursts of Wi-Fi that overload the receiver
        plain, rng = b.radio.fill, np.random.default_rng(3)

        def wifi(lo, n, dest):
            plain(lo, n, dest)
            if 2340 < lo < 2520 and n == 4096 and rng.random() < 0.6:
                np.ctypeslib.as_array(dest, shape=(n,))[1000:3000] = 511 | (511 << 10)
        b.radio.fill = wifi
        got = rescans(b, 4)
        print("  Wi-Fi bursts:", got)
        assert got == [4] * 4, got

        def gone(k):                        # towers known from the last scan, now only noise
            global CELLS
            CELLS = []
        got = rescans(Board(build, None), 12, gone)
        print("  then nothing but noise:", got)
        assert got == [4] + [0] * 11, got
    finally:
        CFO_PPM, CELLS = keep


def test_levels():
    """Two boards side by side must agree, and a rescan must not move the levels
    (Tom, 2026-12-25: 33 against 26, then -1 to -7 after a rescan)."""
    want = {}
    for name, setup in (("a board", {}), ("a deafer converter", {"front_end": -12.0}), ("a hotter one", {"front_end": 9.0}),
                        ("Wi-Fi bursts", {"splatter": (2400, 2700, 0.5, 30)}),
                        ("a strong transmitter nearby", {"splatter": (2495, 2510, 1.0, 48)})):
        b = Board("28_ST7789", None)
        for k, v in setup.items():
            setattr(b.radio, k, v)
        assert rescans(b, 3) == [4] * 3, (name, b.found)
        got = [(d["mhz"], d["level_db"]) for d in b.log if isinstance(d, dict) and d.get("event") == "carrier"]
        for mhz, level in got:
            want.setdefault(round(mhz), level)
            assert abs(level - want[round(mhz)]) < 2.5, (name, mhz, level, want)
        print(f"  {name}: levels", sorted(round(x) for _, x in got[:4]))


def test_many():
    """More carriers than the list once held (12, which Tom's 5.0" reached)."""
    global CELLS
    keep = CELLS
    CELLS = [(2115.0 + 10 * i, 30 + 31 * i, 20) for i in range(9)] + [(1935.0 + 10 * i, 5 + 29 * i, 20) for i in range(6)] + [(2355.0, 301, 20)]
    try:
        got = rescans(Board("28_ST7789", None), 3)
    finally:
        CELLS = keep
    print("  16 carriers:", got)
    assert min(got) >= 15, got


def test_false_cells():
    """An ID must come back in step with its 5 ms period, not just come back."""
    b = Board("28_ST7789", None)
    b.radio.false_ids = [resample_poly(synth.lte_frame(p, np.random.default_rng(p)), 25, 24) for p in range(20, 480, 40)]
    got = rescans(b, 5)
    print("  random IDs at random times:", got)
    assert sum(got) <= 3, got           # of 20


def test_calibration_kept():
    b = Board("28_ST7789", None)
    m = 24

    def started(b):
        return any(isinstance(d, dict) and d.get("event") == "scan_start" for d in b.log)

    def first(b):
        yield 0.5
        yield TAP, 0, 0                         # USB connecting must not skip it
        yield 4
        assert not started(b), "the first start must ask for calibration"
        for x, y in ((m, m), (b.w - m, m), (m, b.h - m), (b.w - m, b.h - m)):
            yield TOUCH, x, y
        yield 2
        assert started(b)

    def second(b):
        b.log.clear()
        yield 0.5
        yield TAP, 0, 0                         # ... nor start it again
        yield 4
        assert started(b), "a saved calibration must be used"
        yield LONG, 0, 0                        # five seconds on BOOT asks for it
        yield 3
        n = len(b.log)
        yield 5
        assert len(b.log) == n, "calibration should be on the screen"
    b.run(first)
    b.run(second)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--shots", type=pathlib.Path)
    a = p.parse_args()
    for build in ("28_ST7789", "35_40_ST7796", "40_ST7796_S3", "50_RGB_S3"):
        print(build)
        Board(build, a.shots).run(full_tour)
        Board(build, a.shots).run(no_signal)
        print("  ok")
    print("levels")
    test_levels()
    test_many()
    test_false_cells()
    test_calibration_kept()
    print("calibration kept ok")
    print("rescans")
    test_rescans()
    print("  ok")


if __name__ == "__main__":
    main()
