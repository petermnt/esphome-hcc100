// Adapted from mtshare/ha-hcc100-ble v0.1.3. Copyright (c) 2026 mtshare.
// SPDX-License-Identifier: MIT
#include "polling.h"

#include <algorithm>
#include <cmath>

namespace esphome::hcc100 {

bool ZoneReading::masks_consistent() const {
  return open_mask && closed_mask && (*open_mask | *closed_mask) == assigned_mask && (*open_mask & *closed_mask) == 0;
}

std::optional<int> ZoneReading::open_count() const {
  if (!masks_consistent())
    return std::nullopt;
  return __builtin_popcount(*open_mask);
}

std::optional<bool> ZoneReading::outputs_open() const {
  if (!masks_consistent())
    return std::nullopt;
  return *open_mask != 0;
}

std::optional<float> ZonePoll::Parameter::in_range(int low, int high) const {
  if (number >= low && number <= high)
    return static_cast<float>(number);
  return std::nullopt;
}

std::optional<int> ZonePoll::Parameter::integer_in_range(int low, int high) const {
  if (integer && number >= low && number <= high)
    return static_cast<int>(number);
  return std::nullopt;
}

void ZonePoll::reset() {
  names_ = {};
  scheduled_name_reads_ = false;
  names_rejected_ = false;
  snapshot_ = {};
  group_ = Group::IDLE;
}

void ZonePoll::begin(bool refresh_names) {
  snapshot_ = {};
  zone_id_ = 1;
  rejected_ = false;
  if (refresh_names) {
    scheduled_name_reads_ = true;
    names_ = {};
  }
  // Automatic naming controls when to retry, including after an empty response.
  // Without that schedule, follow the Python reader's retry-until-named behavior.
  const bool need_names = refresh_names ||
      (!scheduled_name_reads_ && std::none_of(names_.begin(), names_.end(), [](const auto &n) { return n.has_value(); }));
  group_ = need_names ? Group::NAMES : Group::ASSIGNMENT;
  values_ = {};
}

const ZonePoll::GroupInfo &ZonePoll::group_info() const {
  // Order and grouping follow read_state() and _read_system() in the Python reader.
  static constexpr GroupInfo groups[]{
      {"assigned outputs", {224}},
      {"temperature and setpoint", {230, 231, 232}},
      {"demand and open outputs", {229, 238}},
      {"closed outputs", {241, 254}},
      {"System status", {235, 248, 236, 237}},
      {"Supply and outdoor temperatures", {245, 247}},
      {"Supply temperature limits", {244, 215}},
  };
  return groups[static_cast<unsigned>(group_) - static_cast<unsigned>(Group::ASSIGNMENT)];
}

ZonePoll::Request ZonePoll::current_request() const {
  if (group_ == Group::IDLE || group_ == Group::DONE)
    return {};
  if (group_ == Group::NAMES)
    return {"Zone names (1-8)", nullptr, 0};
  const auto &info = group_info();
  return {info.label, &info.ids, group_ < Group::STATUS ? zone_id_ : 0};
}

std::string ZonePoll::Request::describe() const {
  if (label == nullptr)
    return {};
  if (ids == nullptr)
    return label;
  std::string description;
  if (zone != 0)
    description = "Zone " + std::to_string(zone) + " ";
  description += label;
  for (size_t i = 0; i < ids->size() && (*ids)[i] != 0; ++i) {
    description += i == 0 ? " (" : ", ";
    description += std::to_string((*ids)[i]);
  }
  description += ')';
  return description;
}

bool ZonePoll::make_request(std::vector<uint8_t> &payload) const {
  if (group_ == Group::IDLE || group_ == Group::DONE)
    return false;
  JsonDocument doc;
  doc["Session"] = "WickAppDIY";
  auto cmd = doc["Cfg"].to<JsonArray>().add<JsonObject>();
  if (group_ == Group::NAMES) {
    cmd["Cmd"] = "GetName";
    auto zones = cmd["ZoneID"].to<JsonArray>();
    for (unsigned i = 1; i <= snapshot_.zones.size(); ++i)
      zones.add(i);
  } else {
    cmd["Cmd"] = "GetList";
    cmd["Range"] = true;
    auto requested = cmd["IDs"].to<JsonArray>();
    for (int id : group_info().ids)
      if (id != 0)
        requested.add(id);
    if (group_ < Group::STATUS)
      cmd["ZoneID"] = zone_id_;
  }
  if (doc.overflowed())
    return false;
  payload.resize(measureJson(doc));
  return serializeJson(doc, reinterpret_cast<char *>(payload.data()), payload.size()) == payload.size();
}

void ZonePoll::accept_names(JsonObjectConst item) {
  if (item["Cmd"] != "GetName" || !item["ZoneID"].is<JsonArrayConst>() || !item["ZoneName"].is<JsonArrayConst>())
    return;
  auto zone_ids = item["ZoneID"].as<JsonArrayConst>();
  auto names = item["ZoneName"].as<JsonArrayConst>();
  auto name = names.begin();
  for (JsonVariantConst id : zone_ids) {
    if (name == names.end())
      break;
    auto value = (*name).as<JsonString>();
    ++name;
    if (!id.is<unsigned>() || value.isNull())
      continue;
    const auto zone = id.as<unsigned>();
    if (zone >= 1 && zone <= names_.size())
      names_[zone - 1].emplace(value.c_str(), value.size());
  }
}

void ZonePoll::accept(JsonObjectConst item) {
  if (group_ == Group::NAMES) {
    accept_names(item);
    return;
  }
  if (item["Cmd"] != "Resp" || !item["ID"].is<int>() ||
      (group_ < Group::STATUS && (!item["ZoneID"].is<unsigned>() || item["ZoneID"].as<unsigned>() != zone_id_)))
    return;
  const int id = item["ID"].as<int>();
  const auto &requested = group_info().ids;
  auto found = std::find(requested.begin(), requested.end(), id);
  if (id == 0 || found == requested.end())
    return;
  const auto v = item["Val"];
  auto &param = values_[found - requested.begin()];
  param.seen = true;
  param.integer = v.is<int>();
  param.number = v.is<double>() ? v.as<double>() : NAN;
}

void ZonePoll::next_zone() {
  if (zone_id_ < snapshot_.zones.size()) {
    ++zone_id_;
    group_ = Group::ASSIGNMENT;
  } else {
    group_ = Group::STATUS;
  }
}

bool ZonePoll::reject_optional_group() {
  // Room labels and the upper range of controller parameters can be unavailable.
  // Wait for this request's Complete before the next write on the shared cipher.
  const bool optional_names = group_ == Group::NAMES && scheduled_name_reads_;
  if (!optional_names && (group_ < Group::STATUS || group_ > Group::SUPPLY))
    return false;
  rejected_ = true;
  return true;
}

bool ZonePoll::finish_request() {
  if (group_ == Group::NAMES) {
    names_rejected_ = rejected_;
    if (rejected_)
      names_ = {};  // Discard even a partially delivered, explicitly rejected name response.
    rejected_ = false;
    group_ = Group::ASSIGNMENT;
    return true;
  }
  const auto &requested = group_info().ids;
  bool have_group = !rejected_;
  for (size_t i = 0; i < requested.size() && requested[i] != 0; ++i)
    have_group &= values_[i].seen;
  // Incomplete controller-wide parameter groups are optional. They contribute no
  // fields, including any otherwise valid values received in that partial group.
  if (!have_group && group_ < Group::STATUS)
    return false;

  constexpr int MAX_MASK = (1 << 20) - 1;
  auto &zone = snapshot_.zones[zone_id_ - 1];
  auto &system = snapshot_.system;
  switch (group_) {
    case Group::ASSIGNMENT:
      zone.assigned_mask = values_[0].integer_in_range(0, MAX_MASK).value_or(0);
      if (zone.assigned_mask == 0) {
        next_zone();
      } else {
        const auto &name = names_[zone_id_ - 1];
        zone.name = name ? *name : "Zone " + std::to_string(zone_id_);
        group_ = Group::TEMPERATURE;
      }
      break;
    case Group::TEMPERATURE:
      zone.temperature = values_[0].in_range(-30, 100);
      zone.setpoint = values_[1].in_range(-30, 100);
      group_ = Group::OPEN;
      break;
    case Group::OPEN:
      zone.demand = values_[0].in_range(0, 100);
      zone.open_mask = values_[1].integer_in_range(0, MAX_MASK);
      group_ = Group::CLOSED;
      break;
    case Group::CLOSED:
      zone.closed_mask = values_[0].integer_in_range(0, MAX_MASK);
      next_zone();
      break;
    case Group::STATUS:
      if (have_group) {
        system.present = true;
        system.pump = values_[0].integer_in_range(0, 2);
        system.mode = values_[1].integer_in_range(1, 2);
        system.heat_demand = values_[2].in_range(0, 100);
        system.cool_demand = values_[3].in_range(0, 100);
      }
      group_ = Group::SENSORS;
      break;
    case Group::SENSORS:
      if (have_group) {
        system.present = true;
        system.supply_temp = values_[0].in_range(-40, 150);
        system.outdoor_temp = values_[1].in_range(-40, 150);
      }
      group_ = Group::SUPPLY;
      break;
    case Group::SUPPLY:
      if (have_group) {
        system.present = true;
        system.supply_setpoint = values_[0].in_range(-40, 150);
        system.max_supply_temp = values_[1].in_range(-40, 150);
      }
      group_ = Group::DONE;
      break;
    default:
      return false;
  }
  values_ = {};
  rejected_ = false;
  return true;
}

}  // namespace esphome::hcc100
