"""Compare the native test's wire bytes against the installed upstream hcc100_ble package."""

import subprocess
import sys

from hcc100_ble.framing import ENCRYPTED, HANDSHAKE, FrameWriter


def main(binary: str) -> None:
    wire = iter(subprocess.check_output([binary, "--vectors"], text=True).splitlines())
    frames = 0
    for limit in (4, 16, 178, 255):
        writer = FrameWriter(limit)
        for length in (0, 5, limit, limit + 1, 692, 2048, 65535):
            payload = bytes(i % 256 for i in range(length))
            for flags in (HANDSHAKE, ENCRYPTED):
                for expected in writer.encode(payload, flags):
                    frames += 1
                    if next(wire, None) != expected.hex():
                        raise AssertionError(f"Frame {frames} differs, limit {limit}, length {length}")
    if next(wire, None) is not None:
        raise AssertionError("Unexpected extra native frames")
    print(f"{frames} native frames match the upstream Python writer.")


if __name__ == "__main__":
    main(sys.argv[1])
