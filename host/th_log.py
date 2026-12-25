"""Log and plot a Tower Hunter session from its USB serial output.

  python th_log.py log  [--port COM5] [--out drive.jsonl]
  python th_log.py plot drive.jsonl [--out drive.png]
  python th_log.py hunt 2132.5      # tell the board to hunt one carrier
  python th_log.py scan             # tell the board to rescan

The board prints one JSON object per line: scan results ("event": "carrier")
and, while hunting, one reading per snapshot (level_db, pci, snr_db, ...).
"""
from __future__ import annotations

import argparse
import json
import sys
import time


def find_port() -> str:
    """Native USB first (ESP32-C6), then the CYD's USB-serial chips."""
    from serial.tools import list_ports
    ports = list(list_ports.comports())
    for vids in ({0x303A}, {0x1A86, 0x10C4, 0x0403}):       # Espressif; WCH, Silicon Labs, FTDI
        for p in ports:
            if p.vid in vids:
                return p.device
    sys.exit("No board found. Plug it in with a USB data cable, or name the port with --port.")


def open_port(port: str | None):
    import serial
    s = serial.Serial()
    s.port = port or find_port()
    s.baudrate = 921600     # the CYD's rate; native USB ignores it
    s.timeout = 0.5
    s.dtr = s.rts = False   # on a CYD these lines are wired to reset
    s.open()
    return s


def cmd_log(a):
    s = open_port(a.port)
    out = open(a.out, "a") if a.out else None
    print("logging, Ctrl-C to stop", file=sys.stderr)
    try:
        while True:
            raw = s.readline().decode(errors="replace").strip()
            if not raw.startswith("{"):
                continue
            try:
                d = json.loads(raw)
            except json.JSONDecodeError:
                continue
            d["host_time"] = time.time()
            if out:
                out.write(json.dumps(d) + "\n")
                out.flush()
            if d.get("event") == "carrier":
                print(f"carrier {d['mhz']:7.1f} MHz {d['band']:6s} PCI {d['pci']:4d}  "
                      f"{d['level_db']:+5.1f} dB  SNR {d['snr_db']:4.1f}")
            elif "level_db" in d:
                bar = "#" * max(0, min(40, int(d["level_db"] / 1.5)))
                pci = d["pci"] if d["pci"] >= 0 else "  -"
                print(f"{d['mhz']:7.1f}  PCI {pci:>3}  {d['level_db']:+5.1f} dB  {bar}")
            else:
                print(raw)
    except KeyboardInterrupt:
        pass


def cmd_send(text: str, port: str | None):
    s = open_port(port)
    s.write((text + "\n").encode())
    s.flush()


def cmd_plot(a):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    rows = [json.loads(l) for l in open(a.file) if l.strip()]
    rows = [r for r in rows if "level_db" in r and "t" in r]
    if not rows:
        sys.exit("no hunt readings in that log")
    t0 = rows[0]["t"]
    t = [(r["t"] - t0) / 1000 for r in rows]
    lv = [r["level_db"] for r in rows]
    fig, ax = plt.subplots(figsize=(10, 4), dpi=150)
    fig.patch.set_facecolor("#0b0b0b")
    ax.set_facecolor("#0b0b0b")
    ax.plot(t, lv, color="#3ce65a", lw=1.5)
    for r, x in zip(rows, t):
        if r.get("pci", -1) >= 0:
            ax.plot(x, r["level_db"], ".", color="#3cc8ff", ms=3)
    ax.set_xlabel("seconds", color="#bbbbbb")
    ax.set_ylabel("dB over noise floor", color="#bbbbbb")
    ax.tick_params(colors="#bbbbbb")
    for sp in ax.spines.values():
        sp.set_color("#444444")
    ax.set_title(f"Tower Hunter: {rows[0]['mhz']:.1f} MHz  (blue dots: cell ID decoded)", color="white")
    fig.tight_layout()
    fig.savefig(a.out or a.file.rsplit(".", 1)[0] + ".png")


def main():
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="cmd", required=True)
    l = sub.add_parser("log")
    l.add_argument("--port")
    l.add_argument("--out")
    pl = sub.add_parser("plot")
    pl.add_argument("file")
    pl.add_argument("--out")
    h = sub.add_parser("hunt")
    h.add_argument("mhz", type=float)
    h.add_argument("--port")
    sc = sub.add_parser("scan")
    sc.add_argument("--port")
    a = p.parse_args()
    if a.cmd == "log":
        cmd_log(a)
    elif a.cmd == "plot":
        cmd_plot(a)
    elif a.cmd == "hunt":
        cmd_send(f"TH HUNT {a.mhz}", a.port)
    elif a.cmd == "scan":
        cmd_send("TH SCAN", a.port)


if __name__ == "__main__":
    main()
