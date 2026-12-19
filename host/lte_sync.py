"""Reference LTE cell detector: finds a cell's PSS and SSS in a short I/Q burst.

This is the readable spec for the firmware in firmware/main/detect.c. It works on
any sample rate: subcarriers are evaluated by direct DFT at their exact
frequencies, so the 16 MS/s ESP32-C6 capture never has to be resampled to the
LTE grid.

Background (3GPP TS 36.211, section 6.11):
  * Every LTE cell sends a Primary Sync Signal (PSS) twice per 10 ms frame.
    It is one of three Zadoff-Chu sequences, which gives N_ID2 (0, 1 or 2).
  * The Secondary Sync Signal (SSS) sits in the OFDM symbol just before it
    (FDD) and gives N_ID1 (0..167) plus which half of the frame we are in.
  * Physical Cell ID: PCI = 3 * N_ID1 + N_ID2 (0..503).
Both occupy the 62 subcarriers around the carrier's centre, about 0.93 MHz,
whatever the carrier's width, so a 2 MS/s view of the centre is enough.
"""
from __future__ import annotations

import numpy as np

SCS = 15e3                      # subcarrier spacing, Hz
T_SYM = 1 / SCS                 # useful OFDM symbol, 66.67 us
T_SSS_TO_PSS = 2192 / 30.72e6   # SSS start to PSS start (normal CP), 71.35 us
PSS_ROOTS = (25, 29, 34)
SUBCARRIERS = np.r_[-31:0, 1:32]  # the 62 used subcarriers; DC is empty


def pss_seq(nid2: int) -> np.ndarray:
    u = PSS_ROOTS[nid2]
    n = np.arange(62)
    m = np.where(n < 31, n * (n + 1), (n + 1) * (n + 2))
    return np.exp(-1j * np.pi * u * m / 63)


def _mseq(taps: tuple[int, ...]) -> np.ndarray:
    x = [0, 0, 0, 0, 1]
    for i in range(26):
        x.append(sum(x[i + t] for t in taps) % 2)
    return 1 - 2 * np.array(x)


S_T = _mseq((0, 2))          # x(i+5) = x(i+2) + x(i)
C_T = _mseq((0, 3))          # x(i+5) = x(i+3) + x(i)
Z_T = _mseq((0, 1, 2, 4))    # x(i+5) = x(i+4) + x(i+2) + x(i+1) + x(i)


def sss_m0_m1(nid1: int) -> tuple[int, int]:
    qp = nid1 // 30
    q = (nid1 + qp * (qp + 1) // 2) // 30
    mp = nid1 + q * (q + 1) // 2
    m0 = mp % 31
    m1 = (m0 + mp // 31 + 1) % 31
    return m0, m1


def sss_seq(nid1: int, nid2: int, second_half: bool) -> np.ndarray:
    m0, m1 = sss_m0_m1(nid1)
    n = np.arange(31)
    s0 = S_T[(n + m0) % 31]
    s1 = S_T[(n + m1) % 31]
    c0 = C_T[(n + nid2) % 31]
    c1 = C_T[(n + nid2 + 3) % 31]
    z0 = Z_T[(n + (m0 % 8)) % 31]
    z1 = Z_T[(n + (m1 % 8)) % 31]
    d = np.empty(62)
    if not second_half:          # subframe 0
        d[0::2] = s0 * c0
        d[1::2] = s1 * c1 * z0
    else:                        # subframe 5
        d[0::2] = s1 * c0
        d[1::2] = s0 * c1 * z1
    return d


# All 504 x 2 SSS hypotheses, precomputed: shape (3, 2, 168, 62).
SSS_TABLE = np.array([[[sss_seq(n1, n2, h) for n1 in range(168)] for h in (0, 1)] for n2 in range(3)])


def symbol_waveform(values: np.ndarray, fs: float, n: int) -> np.ndarray:
    """Time-domain samples (no CP) of 62 subcarrier values at sample rate fs."""
    t = np.arange(n) / fs
    return np.exp(2j * np.pi * SCS * np.outer(t, SUBCARRIERS)) @ values


def demod(y: np.ndarray, start: float, fs: float) -> np.ndarray:
    """Direct DFT of one useful symbol beginning at fractional sample `start`."""
    i0 = int(np.floor(start))
    n = int(round(T_SYM * fs))
    seg = y[i0:i0 + n]
    t = (np.arange(len(seg)) + i0 - start) / fs
    return np.exp(-2j * np.pi * SCS * np.outer(SUBCARRIERS, t)) @ seg / len(seg)


def to_baseband(iq: np.ndarray, fs: float, shift_hz: float, out_fs: float = 2e6):
    """Mix the carrier centre to 0 Hz, low-pass to +-0.6 MHz, decimate to ~out_fs."""
    from scipy.signal import firwin, lfilter
    dec = max(1, int(round(fs / out_fs)))
    x = iq * np.exp(-2j * np.pi * shift_hz * np.arange(len(iq)) / fs)
    h = firwin(8 * dec + 1, 0.6e6, fs=fs)
    x = lfilter(h, 1, x)[len(h) // 2::dec]
    return x, fs / dec


PSS_SEGMENTS = 4


def pss_search(y: np.ndarray, fs: float, offsets_hz=np.arange(-60e3, 61e3, 20e3)):
    """PSS search over N_ID2 and a few frequency hypotheses.

    Stage 1 is a segmented (partly non-coherent) correlation, which tolerates
    +-10 kHz of error per hypothesis. Its candidates are then re-scored with a
    full coherent correlation at the refined offset: this breaks the PSS's
    time/frequency ambiguity (a Zadoff-Chu sequence off by ~one subcarrier
    still correlates, at a shifted time).

    Returns refined candidates (metric, nid2, position, cfo_hz), best first. The metric is the share
    of the window's energy that matches the PSS (0..1), so it does not depend on
    the receiver gain: noise gives ~1/133, a clean strong cell approaches 1.
    """
    n = int(round(T_SYM * fs))
    seg = n // PSS_SEGMENTS
    p = np.abs(y) ** 2
    e_win = np.convolve(p, np.ones(n), "valid")
    m = len(e_win)
    cands = []
    for nid2 in range(3):
        tmpl = symbol_waveform(pss_seq(nid2), fs, n)
        e_t = np.sum(np.abs(tmpl) ** 2)
        for fo in offsets_hz:
            t = tmpl * np.exp(2j * np.pi * fo * np.arange(n) / fs)
            parts = [np.correlate(y[s * seg:len(y) - n + (s + 1) * seg], t[s * seg:(s + 1) * seg], "valid")[:m]
                     for s in range(PSS_SEGMENTS)]
            acc = sum(np.abs(c) for c in parts)
            metric = acc ** 2 / (e_win * e_t + 1e-30)
            k = int(np.argmax(metric))
            ph = np.angle(sum(parts[s + 1][k] * np.conj(parts[s][k]) for s in range(PSS_SEGMENTS - 1)))
            cands.append((metric[k], nid2, k, fo + ph / (2 * np.pi * seg / fs)))
    cands.sort(reverse=True)
    refined = []
    for _, nid2, k, cfo in cands[:6]:
        best = (0.0, -1, 0, 0.0)
        tmpl = symbol_waveform(pss_seq(nid2), fs, n)
        e_t = np.sum(np.abs(tmpl) ** 2)
        for f in (cfo - 2e3, cfo, cfo + 2e3):
            t = tmpl * np.exp(2j * np.pi * f * np.arange(n) / fs)
            for kk in range(max(0, k - 2), min(m, k + 3)):
                c = np.abs(np.vdot(t, y[kk:kk + n])) ** 2 / (e_win[kk] * e_t + 1e-30)
                if c > best[0]:
                    best = (float(c), nid2, kk, float(f))
        if not any(abs(b[3] - best[3]) < 5e3 and abs(b[2] - best[2]) < 3 and b[1] == best[1] for b in refined):
            refined.append(best)
    refined.sort(reverse=True)
    return refined


def detect(iq: np.ndarray, fs: float, centre_offset_hz: float = 0.0, threshold: float = 0.25):
    """Find one cell in a burst. Returns a dict, or None if no PSS clears threshold."""
    y, fs2 = to_baseband(iq, fs, centre_offset_hz)
    cands = pss_search(y, fs2)
    if not cands or cands[0][0] < threshold:
        return None
    # The PSS alone cannot tell a frequency offset of ~2 subcarriers from a
    # timing shift, so decode the SSS under every strong candidate and keep the
    # one whose SSS matches best.
    best = None
    for metric, nid2, pos, cfo in cands:
        if metric < 0.6 * cands[0][0]:
            break
        sss_start = pos - T_SSS_TO_PSS * fs2
        if sss_start < 0:
            continue
        yc = y * np.exp(-2j * np.pi * cfo * np.arange(len(y)) / fs2)
        H = demod(yc, pos, fs2) / pss_seq(nid2)
        z = demod(yc, sss_start, fs2) * np.conj(H)
        scores = SSS_TABLE[nid2] @ z.real  # (2, 168)
        half, nid1 = np.unravel_index(np.argmax(scores), scores.shape)
        quality = scores[half, nid1] / (np.sqrt(62) * np.linalg.norm(z) + 1e-30)
        if best is None or quality > best["sss_quality"]:
            s_sorted = np.sort(scores.ravel())
            noise = np.sum(np.abs(np.diff(H)) ** 2) / 2
            best = {
                "pci": int(3 * nid1 + nid2),
                "nid1": int(nid1),
                "nid2": nid2,
                "subframe": 5 if half else 0,
                "metric": metric,
                "sss_quality": float(quality),
                "sss_margin": float(s_sorted[-1] / max(1e-30, s_sorted[-2])),
                "cfo_hz": cfo,
                "snr_db": float(10 * np.log10(np.sum(np.abs(H) ** 2) / max(1e-30, noise))),
            }
    if best is None:  # sync pair cut off by the burst start: report N_ID2 only
        metric, nid2, pos, cfo = cands[0]
        return {"pci": None, "nid2": nid2, "metric": metric, "cfo_hz": cfo}
    return best
