"""Builds host/c_harness.c with the firmware's th_dsp.c and checks it on synthetic LTE.

Captures are quantised to the C6's 10-bit I/Q and packed like its capture
buffer, so the C code sees exactly what it sees on the board.
"""
import json
import pathlib
import subprocess
import tempfile

import numpy as np

import synth

HERE = pathlib.Path(__file__).parent
DSP = HERE.parent / "firmware" / "main" / "tower"
EXE = pathlib.Path(tempfile.gettempdir()) / "th_c_harness"


def build():
    subprocess.check_call(["cc", "-O2", "-Wall", "-I", str(DSP), str(HERE / "c_harness.c"), str(DSP / "th_dsp.c"),
                           "-lm", "-o", str(EXE)])


def pack(iq: np.ndarray, rms: float = 60.0) -> bytes:
    x = iq / np.sqrt(np.mean(np.abs(iq) ** 2)) * rms
    i = np.clip(np.round(x.real), -512, 511).astype(np.int32)
    # ESP-SDR writes (I, -Q) to both the C6 dump and CAP20 payload.
    q = np.clip(np.round(-x.imag), -512, 511).astype(np.int32)
    w = (i & 0x3FF) | ((q & 0x3FF) << 10)
    return w.astype("<u4").tobytes()


def run(iq, shift=0.0, span=100e3, rms=60.0):
    with tempfile.NamedTemporaryFile(suffix=".bin") as f:
        f.write(pack(iq, rms))
        f.flush()
        out = subprocess.check_output([str(EXE), f.name, str(shift), str(span)], text=True)
    return json.loads(out)


def main():
    build()
    for snr in (10, 0, -3):
        ok = 0
        for seed in range(20):
            pci = (37 * seed + 5) % 504
            r = run(synth.capture(pci, snr, (-1) ** seed * 35e3, start=0, seed=seed))
            ok += r["pci"] == pci
        print(f"snr {snr:+d} dB: {ok}/20 correct PCI")
        assert ok >= (19 if snr >= 0 else 15), ok
    r = run(synth.capture(214, 10, 4e3, offset_hz=-2.3e6, start=0), shift=-2.3e6)
    print("off-centre carrier:", r)
    assert r["pci"] == 214
    for rms in (8, 300):
        r = run(synth.capture(99, 10, 0, start=0), rms=rms)
        print(f"rms {rms}:", r["pci"], r["power_db"], r["sync_db"])
        assert r["pci"] == 99
    rng = np.random.default_rng(3)
    hits = []
    for _ in range(30):
        r = run(rng.standard_normal(16380) + 1j * rng.standard_normal(16380))
        hits.append(r["metric"])
    print("noise: found", sum(m > 0 for m in hits), "of 30")
    assert sum(m > 0 for m in hits) == 0
    # A random-start burst contains the sync pair only ~1 time in 5.
    found = sum(run(synth.capture(321, 10, 1e4, seed=s))["pci"] == 321 for s in range(40))
    print("random-start bursts with a decoded PCI:", found, "/ 40")


if __name__ == "__main__":
    main()
