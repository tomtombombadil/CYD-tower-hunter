"""Synthetic LTE downlink for testing: random data, PSS and SSS, at any rate.

Builds 10 MHz (50 RB) normal-CP OFDM at 15.36 MS/s, then resamples it to the
ESP32-C6's 16 MS/s with a frequency offset and noise added.
"""
from __future__ import annotations

import numpy as np
from scipy.signal import resample_poly

from lte_sync import pss_seq, sss_seq

FS_LTE = 15.36e6
NFFT = 1024
N_SC = 600                      # 50 RB x 12
CP0, CP = 80, 72                # at 15.36 MS/s


def lte_frame(pci: int, rng: np.random.Generator, subframes: int = 10) -> np.ndarray:
    nid1, nid2 = divmod(pci, 3)
    out = []
    for sf in range(subframes):
        for slot in range(2):
            for sym in range(7):
                X = np.zeros(NFFT, complex)
                qpsk = (rng.choice([-1, 1], N_SC) + 1j * rng.choice([-1, 1], N_SC)) / np.sqrt(2)
                k = np.r_[-300:0, 1:301]
                X[k % NFFT] = qpsk
                if slot == 0 and sf in (0, 5) and sym in (5, 6):
                    X[np.r_[-36:0, 1:37] % NFFT] = 0           # guard around sync
                    d = pss_seq(nid2) if sym == 6 else sss_seq(nid1, nid2, sf == 5)
                    X[np.r_[-31:0, 1:32] % NFFT] = d
                x = np.fft.ifft(X) * np.sqrt(NFFT)
                cp = CP0 if sym == 0 else CP
                out.append(np.r_[x[-cp:], x])
    return np.concatenate(out)


def capture(pci: int, snr_db: float, cfo_hz: float, offset_hz: float = 0.0, n: int = 16380,
            seed: int = 0, start: int | None = None) -> np.ndarray:
    """One 16 MS/s burst of n samples, starting at a random point of the frame."""
    rng = np.random.default_rng(seed)
    x = lte_frame(pci, rng)
    x = resample_poly(x, 25, 24)                 # 15.36 -> 16 MS/s
    fs = 16e6
    if start is None:
        start = int(rng.integers(0, len(x) - n))
    x = x[start:start + n]
    t = np.arange(n) / fs
    x = x * np.exp(2j * np.pi * (cfo_hz + offset_hz) * t)
    p = np.mean(np.abs(x) ** 2)
    noise = np.sqrt(p / 10 ** (snr_db / 10) / 2) * (rng.standard_normal(n) + 1j * rng.standard_normal(n))
    return x + noise
