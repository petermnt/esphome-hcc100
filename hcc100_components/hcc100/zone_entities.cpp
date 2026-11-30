#include "zone_entities.h"

#include <cmath>
#include <optional>

#include "esphome/core/controller_registry.h"
#include "polling.h"

namespace esphome::hcc100 {
namespace {

void publish_number(sensor::Sensor *sensor, std::optional<float> value) {
  if (sensor != nullptr && (value || (sensor->has_state() && !std::isnan(sensor->state))))
    sensor->publish_state(value.value_or(NAN));
}

void publish_binary(binary_sensor::BinarySensor *sensor, std::optional<bool> value) {
  if (sensor == nullptr)
    return;
  if (value.has_value())
    sensor->publish_state(*value);
  else
    sensor->invalidate_state();
}

void publish_zone(const ZoneSensors &entities, const ZoneReading &zone) {
  publish_number(entities.temperature, zone.temperature);
  publish_number(entities.setpoint, zone.setpoint);
  publish_number(entities.demand, zone.demand);
  publish_number(entities.open_count, zone.open_count());
  publish_binary(entities.outputs_open, zone.outputs_open());
  // The upstream masks use at most 20 bits and fit exactly into an ESPHome float sensor.
  publish_number(entities.assigned_mask, zone.assigned_mask ? std::optional<float>(zone.assigned_mask) : std::nullopt);
  publish_number(entities.open_mask, zone.open_mask);
  publish_number(entities.closed_mask, zone.closed_mask);
  publish_binary(entities.masks_consistent,
                 zone.assigned_mask ? std::optional<bool>(zone.masks_consistent()) : std::nullopt);
}

void publish_system(const SystemEntities &entities, const SystemReading &system) {
  publish_number(entities.heat_demand, system.heat_demand);
  publish_number(entities.cool_demand, system.cool_demand);
  publish_number(entities.supply_setpoint, system.supply_setpoint);
  publish_number(entities.max_supply_temp, system.max_supply_temp);
  publish_number(entities.supply_temp, system.supply_temp);
  publish_number(entities.outdoor_temp, system.outdoor_temp);
  publish_number(entities.pump, system.pump);
  publish_number(entities.mode, system.mode);
}

}  // namespace

void ZoneEntities::publish(const PollSnapshot &snapshot) {
  for (size_t index = 0; index < zones_.size(); ++index)
    publish_zone(zones_[index], snapshot.zones[index]);
  publish_system(system_, snapshot.system);
}

void ZoneEntities::publish_firmware(const std::string &version) {
  if (system_.firmware != nullptr && !version.empty())
    system_.firmware->publish_state(version);
}

void ZoneEntities::invalidate() {
  const ZoneReading empty_zone{};
  for (const auto &entities : zones_)
    publish_zone(entities, empty_zone);
  publish_system(system_, SystemReading{});
  if (system_.firmware != nullptr && system_.firmware->has_state()) {
    system_.firmware->set_has_state(false);
#if defined(USE_TEXT_SENSOR) && defined(USE_CONTROLLER_REGISTRY)
    ControllerRegistry::notify_text_sensor_update(system_.firmware);
#endif
  }
}

}  // namespace esphome::hcc100
