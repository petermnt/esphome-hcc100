# esphome-hcc100

An ESPHome component in development for reading Resideo HCC100 underfloor heating controllers over Bluetooth. The aim is for an ESP32 to keep the authenticated controller session alive while Home Assistant restarts.

The current package contains a native C++ frame reader and writer. Host tests compare the wire format against the upstream Python implementation. Controller authentication, the Bluetooth connection and sensor entities are still to be implemented.

## Try the package in a development build

An ESP32 node can load the development branch with this package entry.

```yaml
packages:
  hcc100:
    url: https://github.com/petermnt/esphome-hcc100
    ref: dev
    files: [hcc100.yaml]
    refresh: 0s
```

The example node includes the same package from the local checkout. Use ESPHome 2026.11.1 to validate and compile it. [Example configuration](examples/esp32.yaml)

```sh
esphome config examples/esp32.yaml
esphome compile examples/esp32.yaml
```

The example requires no credentials. The current milestone can be tested entirely on a development machine.

## Run the protocol tests

Run these commands in the repository root with a Python 3.13+ virtual environment active and a C++17 compiler available.

```sh
git submodule update --init tests/reference
python -m pip install './tests/reference[dev]'
python -m pytest -q tests/reference/tests
c++ -std=c++17 -Wall -Wextra -Werror tests/test_framing.cpp hcc100_components/hcc100/framing.cpp -o /tmp/hcc100-framing-test
/tmp/hcc100-framing-test
python tests/check_framing.py /tmp/hcc100-framing-test
```

The native tests exercise fragmentation, reassembly, sequence wraparound, malformed packets and buffer limits. The Python comparison checks the bytes the C++ writer emits for each test message.

## Upstream

The framing implementation is adapted from mtshare’s MIT-licensed HCC100 reader. The test submodule pins v0.1.3 at `66018a79c6531092d282743b84fcd036b0947da0`. Its Python package and simulated controller run on the development machine. [Upstream reader](https://github.com/mtshare/ha-hcc100-ble/tree/66018a79c6531092d282743b84fcd036b0947da0) · [License](LICENSE)
