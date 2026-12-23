"""Read-only HCC100 Bluetooth client."""

import re

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import (
    esp32,
    esp32_ble,
    esp32_ble_client,
    esp32_ble_tracker,
    text_sensor,
)
from esphome.components.const import CONF_SCAN_PARAMETERS
from esphome.const import CONF_CONTINUOUS, CONF_ID, CONF_MAC_ADDRESS, ENTITY_CATEGORY_DIAGNOSTIC
from esphome.core import CORE, TimePeriod
from esphome.core.config import Device

from .entities import ZONE_SCHEMA, setup_entities, validate_entities

AUTO_LOAD = ["binary_sensor", "esp32_ble_client", "json", "sensor", "text_sensor"]
DEPENDENCIES = ["esp32", "esp32_ble_tracker"]
Hcc100 = cg.esphome_ns.namespace("hcc100").class_("Hcc100", esp32_ble_client.BLEClientBase)


def controller_address(value):
    value = cv.string_strict(value)
    if value == "auto":
        return value
    if not re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}", value):
        raise cv.Invalid("expected auto or a Bluetooth MAC address (XX:XX:XX:XX:XX:XX)")
    address = cv.mac_address(value)
    if not any(address.parts):
        raise cv.Invalid("the HCC100 MAC address cannot be all zeros")
    if all(byte == 0xFF for byte in address.parts):
        raise cv.Invalid("the HCC100 MAC address cannot be the broadcast address")
    return address


def fingerprint(value):
    value = cv.string_strict(value)
    if not re.fullmatch(r"[0-9a-f]{64}|(?:[0-9a-f]{2}:){31}[0-9a-f]{2}", value, re.I):
        raise cv.Invalid("expected a SHA-256 certificate fingerprint (32 hex bytes)")
    return bytes.fromhex(value.replace(":", ""))


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(Hcc100),
            cv.Optional(CONF_MAC_ADDRESS, default="auto"): controller_address,
            cv.Optional("poll_interval", default="15s"): cv.All(
                cv.positive_time_period_milliseconds,
                cv.Range(min=TimePeriod(seconds=15), max=TimePeriod(seconds=300)),
            ),
            cv.Optional("controller_device"): cv.use_id(Device),
            cv.Optional("auto_zone_names", default=False): cv.boolean,
            cv.Optional("stop_scan_when_authenticated", default=False): cv.boolean,
            cv.Optional("zones", default=[]): cv.ensure_list(ZONE_SCHEMA),
            cv.Optional("certificate_sha256"): fingerprint,
            cv.Optional("pairing_status"): text_sensor.text_sensor_schema(
                entity_category=ENTITY_CATEGORY_DIAGNOSTIC
            ),
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(esp32_ble_tracker.ESP_BLE_DEVICE_SCHEMA),
    validate_entities,
    esp32_ble.consume_connection_slots(1, "hcc100"),
)


async def to_code(config):
    esp32.require_mbedtls_ecp()
    for option in ("AES_C", "ECDH_C", "ECP_C", "ECP_DP_SECP256R1_ENABLED"):
        esp32.add_idf_sdkconfig_option("CONFIG_MBEDTLS_" + option, True)
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await esp32_ble_tracker.register_client(var, config)
    if config["stop_scan_when_authenticated"]:
        params = CORE.config["esp32_ble_tracker"][CONF_SCAN_PARAMETERS]
        cg.add(var.enable_scan_pause(params[CONF_CONTINUOUS]))
    if config[CONF_MAC_ADDRESS] != "auto":
        cg.add(var.set_address(config[CONF_MAC_ADDRESS].as_hex))
    cg.add(var.set_poll_interval(config["poll_interval"].total_milliseconds))
    await setup_entities(var, config)
    if "certificate_sha256" in config:
        cg.add(var.set_configured_pin(cg.ArrayInitializer(*config["certificate_sha256"])))
    if "pairing_status" in config:
        sensor = await text_sensor.new_text_sensor(config["pairing_status"])
        cg.add(var.set_status_sensor(sensor))
