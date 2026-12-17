#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#ifdef USE_HCC100_AUTO_NAMES
#include "esphome/core/device.h"
#include "zone_names.h"
#endif

namespace esphome::hcc100 {

struct PollSnapshot;

struct ZoneSensors {
  sensor::Sensor *temperature{};
  sensor::Sensor *setpoint{};
  sensor::Sensor *demand{};
  sensor::Sensor *open_count{};
  binary_sensor::BinarySensor *outputs_open{};
  sensor::Sensor *assigned_mask{};
  sensor::Sensor *open_mask{};
  sensor::Sensor *closed_mask{};
  binary_sensor::BinarySensor *masks_consistent{};
};

struct SystemEntities {
  sensor::Sensor *heat_demand{};
  sensor::Sensor *cool_demand{};
  sensor::Sensor *supply_setpoint{};
  sensor::Sensor *max_supply_temp{};
  sensor::Sensor *supply_temp{};
  sensor::Sensor *outdoor_temp{};
  sensor::Sensor *pump{};
  sensor::Sensor *mode{};
  text_sensor::TextSensor *firmware{};
};

class ZoneEntities {
 public:
  void set_zone_entities(uint8_t number, ZoneSensors sensors) { zones_[number - 1] = sensors; }
  void set_system_entities(SystemEntities entities) { system_ = entities; }
  void publish(const PollSnapshot &snapshot);
  void publish_firmware(const std::string &version);
  void invalidate();

#ifdef USE_HCC100_AUTO_NAMES
  void set_auto_names(Device *controller) { controller_ = controller; }
  void set_zone_device(uint8_t number, Device *device) { devices_[number - 1] = device; }

 protected:
  bool apply_zone_names_();
  ZoneNames names_;

 private:
  Device *controller_{};
  std::array<Device *, 8> devices_{};
  // Device holds a borrowed const char*. Keep its storage alive through API enumeration.
  std::array<std::string, 8> display_names_;
#ifdef USE_HCC100_DEFERRED_ENTITIES
  uint8_t registered_{};
#endif
#endif

 private:
  std::array<ZoneSensors, 8> zones_{};
  SystemEntities system_{};
};

}  // namespace esphome::hcc100
