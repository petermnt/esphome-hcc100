"""Check actual ESPHome code generation for both package install modes."""

import argparse
from pathlib import Path
import re


def registration_lists(code):
    # ESPHome 2026.12 replaced App.register_* calls with static pointer arrays.
    lists = re.findall(r"APP_(DEVICE|BINARY_SENSOR|SENSOR|TEXT_SENSOR)_LIST (?:PROGMEM )?= \{([^}]*)\};", code)
    if lists:
        members = {kind: set(re.findall(r"\b\w+?__(\w+)__pstorage", body)) for kind, body in lists}
        devices = members.pop("DEVICE")
        entities = set().union(*members.values())
        configured = set(re.findall(r"Application::configure_(?:binary_sensor|sensor|text_sensor)\((\w+),", code))
        assert entities == configured
        return devices, entities, True
    devices = set(re.findall(r"App\.register_device\((\w+)\);", code))
    entities = set(re.findall(r"App\.register_(?:binary_sensor|sensor|text_sensor)\((\w+),", code))
    return devices, entities, False


def check_diagnostics(code, decimals):
    expected = {
        "last_disconnect_reason": ("text_sensor", "Last disconnect reason"),
        "last_failed_request": ("text_sensor", "Last failed request"),
        "last_session_duration": ("sensor", "Last session duration"),
        "successful_polls": ("sensor", "Successful polls"),
        "esp32_uptime": ("sensor", "ESP32 uptime"),
        "connected_rssi": ("sensor", "Connected RSSI"),
        "supervision_timeout": ("sensor", "Supervision timeout"),
    }
    (group,) = re.findall(r"->set_diagnostics\(hcc100::Diagnostics\{([^}]+)\}\);", code)
    fields = dict(re.findall(r"\.(\w+) = (\w+),", group))
    assert list(fields) == list(expected)
    for field, (kind, name) in expected.items():
        var = fields[field]
        registration = re.search(
            rf'(?:App\.register_|Application::configure_){kind}\({var}, ESPHOME_PSTR\("{name}"\),.*',
            code,
        )
        assert registration, field
        line = registration.group()
        assert "category:diagnostic" in line and "disabled_by_default" not in line, field
        if kind == "sensor":
            assert decimals.get(var) == "0", field
            if field == "connected_rssi":
                assert "dc:signal_strength" in line and "uom:dBm" in line, field
                assert f"{var}->set_state_class(sensor::STATE_CLASS_MEASUREMENT);" in code, field
                continue
            assert f"{var}->set_state_class(" not in code, field
            if field == "successful_polls":
                assert "uom:" not in line and "dc:" not in line, field
            else:
                unit = "ms" if field == "supervision_timeout" else "s"
                assert "dc:duration" in line and f"uom:{unit}" in line, field
    return set(fields.values())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("auto", "explicit"))
    parser.add_argument("source", type=Path, help="generated src/main.cpp")
    args = parser.parse_args()
    code = args.source.read_text()
    automatic = args.mode == "auto"
    # Only the dedicated example opts into pausing the node-wide scanner.
    pauses = re.findall(r"->enable_scan_pause\((\w+)\);", code)
    assert pauses == ([] if automatic else ["true"]), pauses
    addresses = re.findall(r"->set_address\(([^)]+)\);", code)
    assert addresses == ([] if automatic else ["0x020000000001ULL"]), addresses
    zones = range(1, 9) if automatic else (1, 3)
    controller = "hcc100_controller"
    devices = {controller, *(f"hcc100_zone_{n}" for n in zones)}
    registered_devices, registered, static_lists = registration_lists(code)
    assert registered_devices == devices
    assert ("->set_auto_names(hcc100_controller);" in code) == automatic
    slot_devices = re.findall(r"->set_zone_device\((\d+), (\w+)\);", code)
    assert slot_devices == ([(str(n), f"hcc100_zone_{n}") for n in zones] if automatic else [])
    if not automatic:
        assert 'hcc100_zone_1->set_name("Living room");' in code
        assert 'hcc100_zone_3->set_name("Hall");' in code

    bindings = dict(re.findall(r"(\w+)->set_device_\((\w+)\);", code))
    decimals = dict(re.findall(r"(\w+)->set_accuracy_decimals\((\d+)\);", code))
    diagnostics = check_diagnostics(code, decimals)
    deferred = set(re.findall(r"(\w+)->configure_entity_\(", code))
    groups = re.findall(r"->set_(?:system|zone)_entities\((?:(\d+), )?hcc100::\w+\{([^}]+)\}\);", code)
    assert len(groups) == len(devices)
    assert {number for number, _ in groups} == {"", *(str(n) for n in zones)}

    for number, initializer in groups:
        device = f"hcc100_zone_{number}" if number else controller
        fields = dict(re.findall(r"\.(\w+) = (\w+),", initializer))
        assert len(fields) == 9, device
        entities = set(fields.values())
        if not number:
            assert entities.isdisjoint(diagnostics)
            entities.update(diagnostics)
        assert entities == {var for var, bound in bindings.items() if bound == device}, device
        if automatic and number and not static_lists:
            assert entities <= deferred and entities.isdisjoint(registered), device
        else:
            assert entities <= registered and entities.isdisjoint(deferred), device

        if number:
            expected = {"temperature": "1", "setpoint": "1", "demand": "0", "open_count": "0"}
            assert f"{fields['open_count']}->set_state_class(sensor::STATE_CLASS_MEASUREMENT);" in code, device
        else:
            expected = {
                "heat_demand": "0", "cool_demand": "0", "supply_setpoint": "1",
                "max_supply_temp": "1", "supply_temp": "1", "outdoor_temp": "1",
            }
        for field, precision in expected.items():
            assert decimals.get(fields[field]) == precision, f"{device}.{field} precision"
    print(f"Verified {args.mode} address setup, entity registration, diagnostics, device bindings and precision.")


if __name__ == "__main__":
    main()
