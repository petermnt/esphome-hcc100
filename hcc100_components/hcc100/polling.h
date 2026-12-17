// Adapted from mtshare/ha-hcc100-ble v0.1.3. Copyright (c) 2026 mtshare.
// SPDX-License-Identifier: MIT
#pragma once

#include <ArduinoJson.h>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace esphome::hcc100 {

struct ZoneReading {
  std::string name;
  uint32_t assigned_mask{};
  std::optional<uint32_t> open_mask, closed_mask;
  std::optional<float> temperature, setpoint, demand;

  bool masks_consistent() const;
  std::optional<int> open_count() const;
  std::optional<bool> outputs_open() const;
};

struct SystemReading {
  bool present{};
  std::optional<float> heat_demand, cool_demand, supply_setpoint, max_supply_temp, supply_temp, outdoor_temp;
  std::optional<int> pump, mode;
};

struct PollSnapshot {
  std::array<ZoneReading, 8> zones;  // ZoneID 1..8; an unassigned zone has a zero assignment mask.
  SystemReading system;
};

// Advances one read-only request at a time. The session handles the envelope,
// encryption and transport sequencing; a snapshot is visible only after the last Complete.
class ZonePoll {
 public:
  void reset();
  void begin(bool refresh_names);
  bool make_request(std::vector<uint8_t> &payload) const;
  struct Request {
    const char *label{};
    const std::array<int, 4> *ids{};
    unsigned zone{};
    std::string describe() const;
  };
  Request current_request() const;
  void accept(JsonObjectConst item);
  bool reject_optional_group();
  bool finish_request();
  const PollSnapshot *result() const { return group_ == Group::DONE ? &snapshot_ : nullptr; }
  const std::array<std::optional<std::string>, 8> &controller_zone_names() const { return names_; }
  bool zone_names_rejected() const { return names_rejected_; }

 private:
  enum class Group { IDLE, NAMES, ASSIGNMENT, TEMPERATURE, OPEN, CLOSED, STATUS, SENSORS, SUPPLY, DONE };
  struct Parameter {
    bool seen{};
    bool integer{};
    double number{};
    std::optional<float> in_range(int low, int high) const;
    std::optional<int> integer_in_range(int low, int high) const;
  };
  struct GroupInfo {
    const char *label;
    std::array<int, 4> ids;
  };
  const GroupInfo &group_info() const;
  void accept_names(JsonObjectConst item);
  void next_zone();

  Group group_{Group::IDLE};
  unsigned zone_id_{1};
  bool rejected_{};
  bool scheduled_name_reads_{};
  bool names_rejected_{};
  std::array<std::optional<std::string>, 8> names_;
  std::array<Parameter, 4> values_{};
  PollSnapshot snapshot_{};
};

}  // namespace esphome::hcc100
