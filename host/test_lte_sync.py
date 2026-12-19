"""Checks the reference detector on synthetic LTE bursts and on pure noise."""
import numpy as np

import synth
from lte_sync import detect, SSS_TABLE

FS = 16e6
# A burst that surely contains the subframe-0 sync pair: start just before it.
SYNC_START = int(0.4e-3 * FS)  # PSS ends ~0.5 ms into subframe 0


def test_sss_table_unique():
    flat = SSS_TABLE.reshape(-1, 62)
    assert len({tuple(r) for r in flat}) == flat.shape[0]


def test_detects_pci_clean():
    for pci in (0, 37, 214, 503):
        r = detect(synth.capture(pci, 20, 3e3, start=0, seed=pci), FS)
        assert r and r["pci"] == pci, (pci, r)


def test_detects_with_cfo_and_low_snr():
    ok = 0
    for seed in range(10):
        pci = 7 * seed + 11
        r = detect(synth.capture(pci, 0, (-1) ** seed * 35e3, start=0, seed=seed), FS)
        ok += bool(r and r["pci"] == pci)
    assert ok >= 9, ok


def test_off_centre_carrier():
    r = detect(synth.capture(123, 10, 0, offset_hz=2.5e6, start=0), FS, centre_offset_hz=2.5e6)
    assert r and r["pci"] == 123, r


def test_noise_has_no_phantoms():
    rng = np.random.default_rng(1)
    hits = 0
    for _ in range(20):
        n = rng.standard_normal(16380) + 1j * rng.standard_normal(16380)
        hits += detect(n, FS) is not None
    assert hits == 0, hits


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_"):
            fn()
            print("ok", name)
