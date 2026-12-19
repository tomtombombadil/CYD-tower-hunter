"""Grab raw I/Q snapshots from the board and run the reference detector on them.

Uses esp-sdr's own serial protocol, which pauses the Tower Hunter app.
  python capture.py 2132.5 --bursts 20 --save caps/
Send "TH RESUME" (or tap the button) afterwards to return to the app.
"""
from __future__ import annotations

import argparse
import pathlib

import numpy as np

from lte_sync import detect
from th_log import open_port

FS = 16e6


def read_line(s) -> str:
    return s.readline().decode(errors="replace").strip()


def command(s, text: str) -> str:
    s.write((text + "\n").encode())
    for _ in range(50):
        r = read_line(s)
        if r and not r.startswith("{"):
            return r
    raise TimeoutError(text)


def capture(s, n: int = 16380) -> np.ndarray:
    s.write(f"CAP20 {n} 6\n".encode())
    while True:
        h = read_line(s)
        if h.startswith("DATA"):
            break
        if h.startswith("ERR"):
            raise RuntimeError(h)
    count = int(h.split()[1])
    payload = s.read((count * 20 + 7) // 8)
    bits = np.unpackbits(np.frombuffer(payload, np.uint8), bitorder="little")[: count * 20]
    v = bits.reshape(count, 2, 10)
    vals = (v * (1 << np.arange(10))).sum(axis=2).astype(np.int32)
    vals[vals >= 512] -= 1024
    return vals[:, 0] + 1j * vals[:, 1]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("mhz", type=float)
    p.add_argument("--bursts", type=int, default=20)
    p.add_argument("--gain", default="HARDWARE")
    p.add_argument("--port")
    p.add_argument("--save")
    a = p.parse_args()
    s = open_port(a.port)
    s.timeout = 3
    lo = round(a.mhz) + 3  # keep the sync signals clear of the LO leak at DC
    print(command(s, f"FREQ {lo}"))
    print(command(s, "BANDWIDTH 12"))
    print(command(s, "GAIN HARDWARE" if a.gain == "HARDWARE" else f"GAIN MANUAL {a.gain}"))
    out = pathlib.Path(a.save) if a.save else None
    if out:
        out.mkdir(parents=True, exist_ok=True)
    for i in range(a.bursts):
        iq = capture(s)
        if out:
            np.save(out / f"{a.mhz:.1f}_{i:03d}.npy", iq)
        r = detect(iq, FS, centre_offset_hz=(a.mhz - lo) * 1e6, threshold=0.25)
        peak = int(max(np.abs(iq.real).max(), np.abs(iq.imag).max()))
        print(f"burst {i:3d}  peak {peak:3d}  rms {np.sqrt(np.mean(np.abs(iq) ** 2)):6.1f}  ", r or "-")
    s.write(b"TH RESUME\n")


if __name__ == "__main__":
    main()
