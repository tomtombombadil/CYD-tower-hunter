"""Exercise the standalone Mac display with a fake board and a real terminal."""
import contextlib
import fcntl
import json
import os
from pathlib import Path
import pty
import re
import select
import struct
import subprocess
import sys
import termios
import time
import unittest


MONITOR = Path(__file__).with_name("Tower Hunter.command")
ANSI = re.compile(rb"\x1b\[[0-?]*[ -/]*[@-~]")


def expect(fd, *patterns):
    deadline = time.monotonic() + 4
    data = b""
    while time.monotonic() < deadline:
        if select.select([fd], [], [], 0.1)[0]:
            chunk = os.read(fd, 16384)
            if not chunk:
                break
            data += chunk
            text = ANSI.sub(b"", data).decode(errors="replace")
            if all(re.search(p, text, re.I) for p in patterns):
                return data
    raise AssertionError(f"Missing {patterns!r} in {data[-1200:]!r}")


def line(**fields):
    return json.dumps(fields, separators=(",", ":")).encode() + b"\n"


def terminal_mode(fd):
    attrs = termios.tcgetattr(fd)
    # Darwin may flag input for retyping after cbreak. This is transient state.
    attrs[3] &= ~termios.PENDIN
    return attrs


@unittest.skipUnless(sys.platform == "darwin", "requires macOS system Perl")
class MacMonitor(unittest.TestCase):
    def test_keyboard_and_display(self):
        with contextlib.ExitStack() as cleanup:
            board, port = pty.openpty()
            keyboard, screen = pty.openpty()
            cable = cleanup.enter_context(os.fdopen(board, "r+b", buffering=0))
            for fd in (port, keyboard, screen):
                cleanup.callback(os.close, fd)
            fcntl.ioctl(screen, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 100, 0, 0))
            original = terminal_mode(screen)
            proc = cleanup.enter_context(subprocess.Popen(
                ["/usr/bin/perl", str(MONITOR), "--port", os.ttyname(port)],
                stdin=screen, stdout=screen, stderr=screen,
                env={"PATH": "/usr/bin:/bin", "TERM": "xterm-256color"}))
            cleanup.callback(proc.kill)
            expect(keyboard, "tower hunter")
            self.assertFalse(select.select([board], [], [], 0.2)[0], "unexpected command at startup")

            reading = line(t=1200, mhz=2132.5, pci=214, level_db=38.2, snr_db=17.3,
                           power_db=44.5, gain=60, peak=176, metric=0.68, cfo_hz=-3200)
            os.write(board, b"boot log\n{bad json}\n" + reading[:15])
            time.sleep(0.1)
            os.write(board, reading[15:])
            expect(keyboard, r"2132\.5 MHz", r"PCI 214\b", r"SNR 17\.3 dB")

            os.write(keyboard, b"s")
            self.assertEqual(expect(board, "\n"), b"TH SCAN\n")
            os.write(board, line(event="scan_start") + line(
                event="progress", phase="verify", step=2, steps=8, mhz=2142.5, gain=60, found=1))
            expect(keyboard, "verify", "3/8", r"2142\.5")
            for freq, pci in [(2132.5, 214), (2142.5, 37)]:
                os.write(board, line(event="carrier", band="B4/66", mhz=freq, pci=pci,
                                     pcis=1, tdd=0, level_db=21.0, snr_db=9.2, width_mhz=9.0))
            os.write(board, line(event="scan_done", carriers=2, xtal_ppb=-1200, gain=60, floor_db=6.3) + reading)
            expect(keyboard, r"2132\.5", r"2142\.5", r"\b37\b")

            os.write(keyboard, b"n")
            self.assertEqual(expect(board, "\n"), b"TH HUNT 2142.5\n")
            os.write(keyboard, b"1")
            self.assertEqual(expect(board, "\n"), b"TH HUNT 2132.5\n")
            os.write(board, line(event="scan_start") + line(event="scan_done", carriers=0))
            expect(keyboard, "No LTE confirmed")
            os.write(keyboard, b"nr")
            self.assertEqual(expect(board, "\n"), b"TH RESUME\n")

            cable.close()
            expect(keyboard, "Waiting for USB")
            os.write(keyboard, b"q")
            self.assertEqual(proc.wait(timeout=4), 0)
            self.assertEqual(terminal_mode(screen), original)


if __name__ == "__main__":
    unittest.main()
