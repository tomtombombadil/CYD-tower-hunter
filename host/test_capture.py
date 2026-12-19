"""CAP20 wire format, sign and integrity checks, without a connected board."""
import io
import zlib

import numpy as np

from capture import capture


class Reply(io.BytesIO):
    def write(self, command):
        assert command == b"CAP20 3 6\n"
        return len(command)


def test_cap20():
    # Three signed (I, -Q) pairs also exercise the odd 20-bit tail.
    words = [(511, -512), (-512, 511), (37, 41)]
    bits = sum(((i & 1023) | ((q & 1023) << 10)) << (20 * k) for k, (i, q) in enumerate(words))
    payload = bits.to_bytes(8, "little")
    header = f"DATA 3 {zlib.crc32(payload):08x} 1026\n".encode()
    samples = capture(Reply(header + payload), 3)
    np.testing.assert_array_equal(samples, [511 + 512j, -512 - 511j, 37 - 41j])
    for bad in [payload[:-1], bytes([payload[0] ^ 1]) + payload[1:]]:
        try:
            capture(Reply(header + bad), 3)
        except ValueError:
            continue
        raise AssertionError("invalid capture accepted")


if __name__ == "__main__":
    test_cap20()
    print("ok CAP20")
