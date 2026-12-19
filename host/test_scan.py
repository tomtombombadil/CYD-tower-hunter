"""Run a complete C6 scan with the production C sweep, mixer and LTE detector."""
import ctypes as ct
import pathlib
import subprocess
import tempfile

import numpy as np

import synth

HERE = pathlib.Path(__file__).resolve().parent
DSP = HERE.parent / "firmware" / "main" / "tower"
PCI = 214
FILL = ct.CFUNCTYPE(None, ct.c_uint, ct.c_uint, ct.POINTER(ct.c_uint32))


def scan(lib, mode, center):
    rng = np.random.default_rng(42)
    # Every frame has a PSS. Starting late leaves the SSS incomplete.
    good = synth.capture(PCI, 50, 9000, seed=1, start=0)
    second = synth.capture(PCI + 3 if mode == "different" else PCI, 50, 9000, seed=3, start=2200)
    partial = synth.capture(PCI, 50, 9000, seed=2, start=6400)
    limit = {"pss": 0, "once": 1, "different": 2}.get(mode)
    good_bursts = 0

    @FILL
    def fill(lo, count, dest):
        nonlocal good_bursts
        x = 10 * (rng.standard_normal(count) + 1j * rng.standard_normal(count))
        df = center - lo
        if mode != "noise" and abs(df) < 12.5:
            # Tune one continuous 9 MHz-wide channel through the 16 MS/s
            # receiver. Mask frequencies beyond Nyquist before translating.
            burst = good
            if count == len(good) and abs(df) < 5:
                if mode == "off_grid":
                    # At 2142.8 the nominal 2142.5 MHz guess gets convincing
                    # aliases. Vary payload and timing independently for each
                    # snapshot so a repeated match can't come from a replay.
                    burst = synth.capture(PCI, 50, 9000, seed=good_bursts + 23,
                                          start=(good_bursts * 509) % 4700)
                    good_bursts += 1
                elif limit is not None and good_bursts >= limit:
                    burst = partial
                else:
                    burst = second if good_bursts % 2 else good
                    good_bursts += 1
            spectrum = np.fft.fft(burst[:count])
            spectrum[np.abs(np.fft.fftfreq(count) * 16 + df) >= 8] = 0
            x += 70 * np.fft.ifft(spectrum) * np.exp(2j * np.pi * df * np.arange(count) / 16)
        # The C6 delivers (I, -Q), including in the uncompressed ADC words.
        i = np.rint(x.real).astype(np.int32)
        q = np.rint(-x.imag).astype(np.int32)
        np.ctypeslib.as_array(dest, shape=(count,))[:] = (i & 1023) | ((q & 1023) << 10)

    holes, pci, mhz, calibrated = ct.c_int(), ct.c_int(), ct.c_float(), ct.c_int()
    count = lib.run_scan(fill, ct.byref(holes), ct.byref(pci), ct.byref(mhz), ct.byref(calibrated))
    return count, holes.value, pci.value, mhz.value, bool(calibrated.value), good_bursts


def test_scan():
    with tempfile.TemporaryDirectory() as d:
        path = pathlib.Path(d) / "scan.so"
        subprocess.check_call(["cc", "-O2", "-ffp-contract=off", "-Wall", "-shared", "-fPIC", "-I", str(DSP),
                               str(HERE / "scan_harness.c"), str(DSP / "th_dsp.c"), "-lm", "-o", str(path)])
        lib = ct.CDLL(str(path))
        lib.run_scan.argtypes = [FILL, ct.POINTER(ct.c_int), ct.POINTER(ct.c_int),
                                 ct.POINTER(ct.c_float), ct.POINTER(ct.c_int)]
        for mode in ("noise", "pss", "once", "different", "lte", "off_grid"):
            center = 2142.8 if mode == "off_grid" else 2132.5
            result = scan(lib, mode, center)
            count, holes, pci, mhz, calibrated, good_bursts = result
            assert holes == 0, (mode, "unfilled sweep bins", holes)
            if mode in ("lte", "off_grid"):
                assert count == 1 and pci == PCI and abs(mhz - center) < 0.01, (mode, result)
                assert good_bursts >= 2 and calibrated, result
            else:
                assert count == 0 and not calibrated, (mode, result)
                assert good_bursts == {"once": 1, "different": 2}.get(mode, 0), result
            print("ok", mode)


if __name__ == "__main__":
    test_scan()
