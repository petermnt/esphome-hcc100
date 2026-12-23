"""ESPHome entity metadata for controller and per-zone readings."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import binary_sensor, sensor, text_sensor
from esphome.const import (
    CONF_DEVICE_ID,
    CONF_DISABLED_BY_DEFAULT,
    CONF_ID,
    CONF_NAME,
    DEVICE_CLASS_DURATION,
    DEVICE_CLASS_SIGNAL_STRENGTH,
    DEVICE_CLASS_TEMPERATURE,
    ENTITY_CATEGORY_DIAGNOSTIC,
    STATE_CLASS_MEASUREMENT,
    UNIT_CELSIUS,
    UNIT_DECIBEL_MILLIWATT,
    UNIT_MILLISECOND,
    UNIT_PERCENT,
    UNIT_SECOND,
    __version__ as ESPHOME_VERSION,
)
from esphome.core import CORE, Version

TEMP = dict(
    unit_of_measurement=UNIT_CELSIUS,
    device_class=DEVICE_CLASS_TEMPERATURE,
    accuracy_decimals=1,
)
MEASURED_TEMP = dict(**TEMP, state_class=STATE_CLASS_MEASUREMENT)
PERCENT = dict(
    unit_of_measurement=UNIT_PERCENT,
    state_class=STATE_CLASS_MEASUREMENT,
    accuracy_decimals=0,
)
DIAGNOSTIC_NUMBER = dict(entity_category=ENTITY_CATEGORY_DIAGNOSTIC, accuracy_decimals=0)
DIAGNOSTIC_DURATION = sensor.sensor_schema(
    **DIAGNOSTIC_NUMBER, unit_of_measurement=UNIT_SECOND, device_class=DEVICE_CLASS_DURATION
)
DIAGNOSTIC_TEXT = text_sensor.text_sensor_schema(entity_category=ENTITY_CATEGORY_DIAGNOSTIC)

ZONE = {
    "temperature": ("Temperature", sensor.sensor_schema(**MEASURED_TEMP)),
    "setpoint": ("Setpoint", sensor.sensor_schema(**TEMP)),
    "demand": ("Zone demand", sensor.sensor_schema(**PERCENT, icon="mdi:gauge")),
    "open_count": (
        "Open outputs",
        sensor.sensor_schema(state_class=STATE_CLASS_MEASUREMENT, accuracy_decimals=0, icon="mdi:valve"),
    ),
    "outputs_open": ("Outputs open", binary_sensor.binary_sensor_schema(icon="mdi:valve")),
    "assigned_mask": ("Assigned mask", sensor.sensor_schema(**DIAGNOSTIC_NUMBER)),
    "open_mask": ("Open mask", sensor.sensor_schema(**DIAGNOSTIC_NUMBER)),
    "closed_mask": ("Closed mask", sensor.sensor_schema(**DIAGNOSTIC_NUMBER)),
    "masks_consistent": (
        "Masks consistent",
        binary_sensor.binary_sensor_schema(entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    ),
}
MASK_DIAGNOSTICS = {"assigned_mask", "open_mask", "closed_mask", "masks_consistent"}
SYSTEM = {
    "heat_demand": ("System heat demand", sensor.sensor_schema(**PERCENT, icon="mdi:fire")),
    "cool_demand": ("System cool demand", sensor.sensor_schema(**PERCENT, icon="mdi:snowflake")),
    "supply_setpoint": ("Supply water setpoint", sensor.sensor_schema(**TEMP)),
    "max_supply_temp": (
        "Max supply temperature",
        sensor.sensor_schema(**TEMP, entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    ),
    "supply_temp": ("Supply temperature", sensor.sensor_schema(**MEASURED_TEMP)),
    "outdoor_temp": ("Outdoor temperature", sensor.sensor_schema(**MEASURED_TEMP)),
    "pump": ("Pump status", sensor.sensor_schema(**DIAGNOSTIC_NUMBER, icon="mdi:pump")),
    "mode": ("Heat cool mode", sensor.sensor_schema(**DIAGNOSTIC_NUMBER, icon="mdi:sun-snowflake")),
    "firmware": ("Firmware", DIAGNOSTIC_TEXT),
}
DIAGNOSTICS = {
    "last_disconnect_reason": ("Last disconnect reason", DIAGNOSTIC_TEXT),
    "last_failed_request": ("Last failed request", DIAGNOSTIC_TEXT),
    "last_session_duration": ("Last session duration", DIAGNOSTIC_DURATION),
    "successful_polls": ("Successful polls", sensor.sensor_schema(**DIAGNOSTIC_NUMBER)),
    "esp32_uptime": ("ESP32 uptime", DIAGNOSTIC_DURATION),
    "connected_rssi": (
        "Connected RSSI",
        sensor.sensor_schema(
            **DIAGNOSTIC_NUMBER,
            unit_of_measurement=UNIT_DECIBEL_MILLIWATT,
            device_class=DEVICE_CLASS_SIGNAL_STRENGTH,
            state_class=STATE_CLASS_MEASUREMENT,
        ),
    ),
    "supervision_timeout": (
        "Supervision timeout",
        sensor.sensor_schema(
            **DIAGNOSTIC_NUMBER, unit_of_measurement=UNIT_MILLISECOND, device_class=DEVICE_CLASS_DURATION
        ),
    ),
}
ZONE_SCHEMA = cv.Schema(
    {
        cv.Required("number"): cv.int_range(min=1, max=8),
        cv.Required(CONF_NAME): cv.string_strict,
    }
)


def make_entities(device_id, descriptions):
    return {
        key: schema(
            {
                CONF_NAME: name,
                CONF_DEVICE_ID: device_id,
                CONF_DISABLED_BY_DEFAULT: key in MASK_DIAGNOSTICS,
            }
        )
        for key, (name, schema) in descriptions.items()
    }


def validate_entities(config):
    if config["auto_zone_names"] and "controller_device" not in config:
        raise cv.Invalid("auto_zone_names requires controller_device")
    if "controller_device" in config:
        config["system_sensors"] = make_entities(config["controller_device"], SYSTEM)
        config["diagnostics"] = make_entities(config["controller_device"], DIAGNOSTICS)
    seen = set()
    for zone in config["zones"]:
        number = zone["number"]
        if number in seen:
            raise cv.Invalid(f"HCC100 zone {number} is listed multiple times")
        seen.add(number)
        zone[CONF_DEVICE_ID] = cv.sub_device_id(f"hcc100_zone_{number}")
        zone["sensors"] = make_entities(zone[CONF_DEVICE_ID], ZONE)
    return config


async def deferred_zone_sensor(config, binary):
    # Build normal entity metadata and reserve a registry slot at compile time.
    # The C++ reader registers this sensor once its zone has been identified.
    var = cg.new_Pvariable(config[CONF_ID])
    if binary:
        CORE.register_platform_component("binary_sensor", var)
        await binary_sensor.setup_binary_sensor_core_(var, config)
    else:
        CORE.register_platform_component("sensor", var)
        await sensor.setup_sensor_core_(var, config)
    return var


async def entity_group(type_name, entities, *, defer_registration=False):
    members = []
    for key, entity in entities.items():
        binary = key in ("outputs_open", "masks_consistent")
        if defer_registration:
            var = await deferred_zone_sensor(entity, binary)
        elif binary:
            var = await binary_sensor.new_binary_sensor(entity)
        elif key in ("firmware", "last_disconnect_reason", "last_failed_request"):
            var = await text_sensor.new_text_sensor(entity)
        else:
            var = await sensor.new_sensor(entity)
        members.append((key, var))
    return cg.StructInitializer(cg.esphome_ns.namespace("hcc100").struct(type_name), *members)


async def setup_entities(var, config):
    auto_names = config["auto_zone_names"]
    # From 2026.12 the API iterates compile-time lists. Runtime registration
    # is gone, and set_internal() may only be used during boot.
    defer_registration = auto_names and Version.parse(ESPHOME_VERSION) < Version(2026, 12, 0)
    if defer_registration:
        cg.add_define("USE_HCC100_DEFERRED_ENTITIES")
    if auto_names:
        cg.add_define("USE_HCC100_AUTO_NAMES")
        controller = await cg.get_variable(config["controller_device"])
        cg.add(var.set_auto_names(controller))
    if "system_sensors" in config:
        group = await entity_group("SystemEntities", config["system_sensors"])
        cg.add(var.set_system_entities(group))
        diagnostics = await entity_group("Diagnostics", config["diagnostics"])
        cg.add(var.set_diagnostics(diagnostics))
    for zone in config["zones"]:
        group = await entity_group("ZoneSensors", zone["sensors"], defer_registration=defer_registration)
        if auto_names:
            device = await cg.get_variable(zone[CONF_DEVICE_ID])
            cg.add(var.set_zone_device(zone["number"], device))
        cg.add(var.set_zone_entities(zone["number"], group))
