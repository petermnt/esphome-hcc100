# esphome-hcc100

An experimental read-only ESPHome client for the Resideo HCC100 underfloor heating controller. The ESP32 owns the Bluetooth connection and authenticates directly. Home Assistant can display pairing status through the ESPHome API and can reconnect to the ESP32 after a Core restart.

After authenticating, the ESP32 polls the controller on the same encrypted connection, including while Home Assistant is offline. Each assigned zone has a device page with temperature, setpoint, demand, count of open outputs, and an outputs-open binary sensor. The HCC100 has a device page for firmware, system demand, supply and outdoor temperatures, and raw pump and mode codes. Home Assistant lists the controller and zone devices as connected through the ESPHome node.

## Load the development package

Add the package to a Bluetooth Low Energy-capable ESP32 node with Wi-Fi or Ethernet and the ESPHome API enabled. On a new installation, this is the entire HCC100 configuration.

```yaml
packages:
  hcc100: github://petermnt/esphome-hcc100/hcc100.yaml@dev
```

To keep using a particular version of the HCC100 package, replace `dev` with the full commit SHA you tested.

**Upgrading to ESPHome 2026.12.** ESP-IDF 6 uses Mbed TLS 4. If a pinned package fails with `mbedtls/aes.h: No such file or directory`, update the package reference to a revision with PSA Crypto support. The component selects the crypto API at compile time. Existing MAC, certificate and zone settings carry over.

The package uses one BLE client slot and supplies an SNTP clock so the ESP32 can check the certificate dates even while Home Assistant is down. For a dedicated reader that should stay up through long Home Assistant outages, set `reboot_timeout: 0s` under the node’s existing `api:` configuration. ESPHome otherwise defaults to restarting the node after 15 minutes without an API client. [ESPHome API settings](https://esphome.io/components/api/#configuration-variables)

### Pause scanning on a dedicated reader

On an ESP32 dedicated to the HCC100, remove the node's `bluetooth_proxy:` block and add this option under `hcc100:`. The package already includes `esp32_ble_tracker:` for discovery.

```yaml
hcc100:
  stop_scan_when_authenticated: true
```

The ESP32 listens for the controller button, then pauses BLE scanning once authenticated. The connected HCC100 continues to send readings. After a disconnect, the reader resumes continuous scanning during the retry cycle so the next button presses can be detected. A manually started scan with `continuous: false` stays under manual control.

The option defaults to `false`. Leave it off on shared nodes because it pauses scanning for **all** BLE components on the ESP32, including presence tracking.

### How rooms appear in Home Assistant

With the default configuration, the first authenticated poll reads the assigned rooms and their names. A controller room named `Bedroom` becomes a device named **HCC100 Bedroom** with a **Temperature** entity. The optional `hcc100_controller_name` substitution changes the controller name and the prefix for automatically named rooms. Temperatures and setpoints have one decimal place and demand percentages have none.

Automatic discovery reserves eight zone devices. ESPHome 2026.12 and later register all eight sets of entities at build time. Unassigned slots appear as **Zone N** with unknown readings. ESPHome 2026.11 exposes each slot’s entities when it first sees that room assigned. On both versions an assigned room with no usable name gets **HCC100 Zone N**. Duplicate names are distinguished by zone number. Previously discovered rooms keep their names and report unknown readings if unassigned.

Home Assistant generates IDs when it first sees the entities. For room-based IDs such as `sensor.hcc100_bedroom_temperature` on a new installation, pair using the ESPHome log and wait for **Room inventory updated** before adding the node to HA. If HA connects earlier it can assign IDs based on the numbered slots. Device names still update after pairing.

The ESP32 checks assignments every poll. In automatic mode it also checks room labels every five minutes. When it discovers or renames a room, it briefly reconnects Home Assistant's native API client so HA reads the updated inventory. The HCC100 Bluetooth session keeps polling. Names are saved on the ESP32 and restored before HA connects after a reboot. Zone numbers identify the devices, so renaming a room keeps its existing HA entity IDs and automations. A name set by the user in HA takes precedence.

To expose just selected rooms or supply your own device names, add an optional list under the node’s existing `substitutions`. An empty list publishes only the controller. This creates just the listed zone devices and uses their names as written.

```yaml
substitutions:
  hcc100_zones:
    - {number: 1, name: HCC100 Office}
    - {number: 2, name: HCC100 Bedroom}
```

**Upgrading an existing reader.** Keep an existing `hcc100_zones` list for a straightforward upgrade. To switch an existing installation to automatic discovery for the first time, disable this node’s ESPHome config entry in HA before flashing. Pair the updated ESP32, wait for **Room inventory updated** in the ESPHome log, then enable the config entry. This lets HA see the assigned rooms on its first inventory refresh and protects their registry customizations. The same procedure applies when upgrading from the older package that exposed all eight rooms by default.

### Readings, diagnostics and history

**Open outputs** counts the outputs the controller commands open in a zone. **Outputs open** is a binary sensor that turns on when at least one is commanded open. Both describe commands to the actuators. Physical valve position or water flow requires separate feedback.

The HCC100 reports **Assigned mask**, **Open mask** and **Closed mask**. Each bit represents one output. The ESP32 checks that each assigned output appears exactly once across the open and closed masks, and that neither mask includes an unassigned output. It publishes that check as **Masks consistent** and derives the count and binary sensor only from valid masks. Missing or inconsistent masks make both readings unknown. All four per-zone diagnostics are disabled by default. On the controller device, **Pump status** and **Heat cool mode** are range-checked numeric codes from the HCC100.

Home Assistant displays **Open outputs** as a whole number. Its `measurement` state class also enables Recorder statistics. The More info graph uses five-minute minimum, maximum and time-weighted mean values when statistics are available. Hourly summaries remain available long term. For a single output, a mean of `0.4` means it was commanded open for 40% of that interval. To see recent changes, choose **Show more** or open the **Outputs open** on/off timeline. [Home Assistant statistics](https://www.home-assistant.io/docs/configuration/long-term-statistics/) · [History](https://www.home-assistant.io/integrations/history/)

If HA still shows old decimal places after a firmware update, reload the node’s ESPHome entry under **Settings → Devices & services → ESPHome**. The ESP32 keeps its Bluetooth session during the reload. A display precision you chose in an individual entity’s settings takes precedence.

Polling starts immediately after authentication and normally repeats every 15 seconds. The ESP32 publishes each completed scan together. Optional system measurements can be unknown while zone readings remain available. To change the cadence, set `poll_interval` under `hcc100` to a value between `15s` and `300s`.

### Investigate a dropped connection

The package enables seven connection diagnostics on the HCC100 controller device. No extra YAML is required.

| Entity | What to look for |
| --- | --- |
| Last disconnect reason | The first local error, such as a read timeout or rejected reply, or the BLE stack's disconnect code. For example, `0x08` means link timeout and `0x13` means the controller ended the connection. |
| Last failed request | The request in progress, such as `Zone 1 demand and open outputs (229, 238)`, or `None (between polls)`. A request in progress alone does not establish the cause. |
| Last session duration | Seconds from successful authentication to the observed disconnect. Compare several sessions for a repeating cutoff. |
| Successful polls | Complete scans since authentication. The count freezes on disconnect and resets at the next successful authentication. |
| ESP32 uptime | Seconds since the node booted, updated every minute. A drop in uptime indicates an ESP32 restart. |
| Connected RSSI | Signal strength of the connected HCC100 in dBm. Values closer to zero indicate a stronger signal. |
| Supervision timeout | The negotiated BLE link timeout in milliseconds. This is how long the link can go without a valid packet before the Bluetooth stack declares it lost. |

After each complete poll the ESP32 reads both link measurements from its Bluetooth stack, even with scanning paused. They become unknown on disconnect. Check their HA history just before the drop. A brief interruption can occur between samples. These diagnostics leave the negotiated settings and the HCC100 read deadline unchanged.

The first three stay unknown until an authenticated session ends. The ESP32 saves the last disconnect and final poll count to flash once per ended session. Cleanup and unsuccessful pairing attempts leave that record intact. An abrupt reset can leave the previous record in place, so check uptime alongside **Pairing Status** in HA history.

The ESP32 sends read requests by writing to a Bluetooth characteristic. A failed write can be the first symptom of a lost link. For example, `GATT write 0x85 (200ms, RX=0), ESP closing | BLE 0x08 - link timeout` records a failed write after 200 ms, followed by a link timeout event. `RX=1` means a notification arrived while that frame was awaiting acknowledgement. It does not confirm a complete reply. `ESP closing` means the reader requested cleanup, so a subsequent local close (`0x16`) can be a consequence of that request. If the stack supplies no reason, the original write status is still recorded.

### Optional certificate pin

If you already have the controller’s SHA-256 certificate fingerprint from HCC100 Local, you can pin it on the first connection. Add this at the top level of the node configuration. The value accepts 64 hex digits or 32 colon-separated hex bytes.

```yaml
hcc100:
  certificate_sha256: !secret hcc100_certificate_sha256
```

Without a configured fingerprint, the ESP32 saves the controller certificate fingerprint to flash after a successful first authentication. Later connections must match. The saved fingerprint survives a reboot. Each new Bluetooth connection still negotiates fresh session keys.

## Pair at the controller

If you are moving from HCC100 Local, disable its HA config entry before pairing the ESP32. Disconnect the installer app if it is using the controller. Watch **HCC100 Pairing Status** in Home Assistant or the ESPHome log. Pairing runs locally on the ESP32.

1. Wait for **Waiting for controller button**. After a cold boot the status may first say **Waiting for clock**.
2. Press the HCC100 Bluetooth pinhole once. On first setup the ESP32 listens for an advertised name starting with `HCC100` or service UUID `0xF300`. It allows three seconds for other candidates to appear. When **Controller found - confirm on controller** appears, continue to the second press. A configured or previously saved address skips the candidate check.
3. Press the pinhole a second time to open the controller’s connection window. The ESP32 retries a refused connection after three seconds within its original window. You do not need to press anything in Home Assistant.
4. **Authenticating** means the ESP32 subscribed to controller notifications and started the handshake. **Authenticated** means it checked the controller certificate, negotiated fresh keys, and received a complete encrypted response identifying the model as HCC100.

The ESP32 allows 50 seconds from **Controller found - confirm on controller** to complete the handshake. The controller determines how long it accepts a connection after the second press. If the window expires or the link drops, repeat the button sequence when prompted. A fingerprint mismatch or other authentication failure is recorded in the ESPHome log. [Upstream two-press flow](https://github.com/mtshare/ha-hcc100-ble/blob/v0.1.3/custom_components/hcc100_local/config_flow.py)

After the first successful automatic pairing, the ESP32 saves the controller address and certificate fingerprint together. On future boots it waits for that same address. A Home Assistant restart leaves the ESP32's Bluetooth session running.

If multiple HCC100 controllers advertise during discovery, the ESP32 waits. Let all of them stop advertising for a minute, then press the button on just the one you want. You can also select a controller explicitly using its Bluetooth address from HCC100 Local. This is useful when the advertisement contains neither a recognizable name nor the service UUID.

```yaml
substitutions:
  hcc100_mac: !secret hcc100_mac
```

Existing installations can keep their MAC override. An explicit MAC selects that controller while the override is present. Removing it restores any previously saved automatic selection. A reader that has only ever used an explicit MAC discovers the address on its next pairing and checks any certificate pin already stored for that address. If that reader uses automatic room names, follow the config-entry upgrade steps above when first removing the MAC so HA retains the existing room entities during pairing.

## Develop from a local checkout

The examples use a test network and include the package from the checkout. These commands build firmware without contacting a controller. [Automatic controller and room discovery](examples/esp32-auto.yaml) · [Explicit address and rooms](examples/esp32.yaml)

```sh
esphome config examples/esp32-auto.yaml
esphome compile examples/esp32-auto.yaml
```

CI builds both examples on ESPHome 2026.11.1, 2026.12.1 and 2026.12.2. It runs the peer tests with legacy Mbed TLS and with Mbed TLS 4.1.1 using ESP-IDF’s exclusive-buffer setting. To run the protocol tests, use a Python 3.13+ virtual environment, a C++17 compiler, Mbed TLS development headers and libraries (Ubuntu 24.04 package `libmbedtls-dev`), and the ArduinoJson 7.4.3 headers.

```sh
git submodule update --init tests/reference
python -m pip install './tests/reference[dev]'
python -m pytest -q tests/reference/tests
c++ -std=c++17 -Wall -Wextra -Werror tests/test_framing.cpp hcc100_components/hcc100/framing.cpp -o /tmp/hcc100-framing-test
/tmp/hcc100-framing-test
python tests/check_framing.py /tmp/hcc100-framing-test
git clone --branch v7.4.3 --depth 1 https://github.com/bblanchon/ArduinoJson /tmp/hcc100-ArduinoJson
sh tests/run_auth_tests.sh /tmp/hcc100-ArduinoJson/src
```

The [CI workflow](.github/workflows/check.yml) also checks discovery, saved controller bindings, disconnect records, the zone-name cache, and both example firmware configurations. The framing checks compare the native wire format with Python. The peer tests connect each client to the same simulated controller using separate sessions, then compare their read commands and decoded snapshots. They cover repeated polls on one connection, changes in assigned zones, missing system parameters, invalid output masks, split replies, authentication failures and the request reported when a poll fails.

## Upstream

The protocol is adapted from mtshare’s MIT-licensed HCC100 reader. The test submodule pins v0.1.3 at `66018a79c6531092d282743b84fcd036b0947da0`. [Upstream reader](https://github.com/mtshare/ha-hcc100-ble/tree/66018a79c6531092d282743b84fcd036b0947da0) · [License](LICENSE)
