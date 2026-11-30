"""Check the device IDs and entity bindings actually compiled into the example."""

from collections import Counter
from pathlib import Path
import re
import sys


def main():
    code = Path(sys.argv[1]).read_text()
    expected = {"hcc100_controller": 9, "hcc100_zone_1": 9, "hcc100_zone_3": 9}
    devices = re.findall(r"App\.register_device\((\w+)\);", code)
    if set(devices) != set(expected):
        raise SystemExit(f"Unexpected ESPHome devices: {devices}")
    bindings = Counter(re.findall(r"->set_device_\((\w+)\);", code))
    if bindings != expected:
        raise SystemExit(f"Unexpected ESPHome entity assignments: {bindings}")
    print("Verified connected controller and two selected zones with their entity assignments.")


if __name__ == "__main__":
    main()
