// Test adapter: exchange synthetic RCP frames with the upstream Python peer over stdio.
#include "auth_session.h"
#include "framing.h"

#include <ArduinoJson.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

using namespace esphome::hcc100;

static bool decode(const std::string &hex, std::vector<uint8_t> &bytes) {
  if (hex.size() % 2 != 0)
    return false;
  bytes.clear();
  for (size_t i = 0; i < hex.size(); i += 2) {
    const auto nibble = [](char c) {
      if (c >= '0' && c <= '9')
        return c - '0';
      return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    };
    const int high = nibble(hex[i]), low = nibble(hex[i + 1]);
    if (high < 0 || low < 0)
      return false;
    bytes.push_back(static_cast<uint8_t>((high << 4) | low));
  }
  return true;
}

static void emit(const char *label, const uint8_t *data, size_t size) {
  std::printf("%s ", label);
  for (size_t i = 0; i < size; ++i)
    std::printf("%02x", static_cast<unsigned>(data[i]));
  std::putchar('\n');
}

template<typename T> static void field(JsonObject obj, const char *name, const std::optional<T> &value) {
  if (value)
    obj[name] = *value;
  else
    obj[name] = nullptr;
}

static void emit_snapshot(const PollSnapshot &snapshot, const AuthSession &session, bool include_names) {
  JsonDocument json;
  json["firmware"] = session.firmware();
  if (include_names) {
    json["zone_names_rejected"] = session.zone_names_rejected();
    auto names = json["controller_zone_names"].to<JsonArray>();
    for (const auto &name : session.controller_zone_names()) {
      if (name)
        names.add(*name);
      else
        names.add(nullptr);
    }
  }
  JsonArray zones = json["zones"].to<JsonArray>();
  for (size_t i = 0; i < snapshot.zones.size(); ++i) {
    const auto &zone = snapshot.zones[i];
    if (!zone.assigned_mask)
      continue;
    JsonObject out = zones.add<JsonObject>();
    out["zone_id"] = i + 1;
    out["name"] = zone.name;
    out["assigned_mask"] = zone.assigned_mask;
    field(out, "open_mask", zone.open_mask);
    field(out, "closed_mask", zone.closed_mask);
    field(out, "temperature", zone.temperature);
    field(out, "setpoint", zone.setpoint);
    field(out, "demand", zone.demand);
    field(out, "open_count", zone.open_count());
    field(out, "outputs_open", zone.outputs_open());
    out["masks_consistent"] = zone.masks_consistent();
  }
  const auto &system = snapshot.system;
  if (system.present) {
    JsonObject out = json["system"].to<JsonObject>();
    field(out, "heat_demand", system.heat_demand);
    field(out, "cool_demand", system.cool_demand);
    field(out, "supply_setpoint", system.supply_setpoint);
    field(out, "max_supply_temp", system.max_supply_temp);
    field(out, "supply_temp", system.supply_temp);
    field(out, "outdoor_temp", system.outdoor_temp);
    field(out, "pump", system.pump);
    field(out, "mode", system.mode);
  } else {
    json["system"] = nullptr;
  }
  std::cout << "SNAPSHOT ";
  serializeJson(json, std::cout);
  std::cout << '\n';
}

int main(int argc, char **argv) {
  if (argc < 4 || argc > 6)
    return 2;
  std::vector<uint8_t> pin;
  if (std::string(argv[1]) != "-" && (!decode(argv[1], pin) || pin.size() != 32))
    return 2;
  const auto now = std::strtoll(argv[2], nullptr, 10);
  const auto payload_limit = static_cast<size_t>(std::strtoul(argv[3], nullptr, 10));
  const unsigned polls = argc >= 5 ? std::strtoul(argv[4], nullptr, 10) : 0;
  const unsigned refresh_on_poll = argc == 6 ? std::strtoul(argv[5], nullptr, 10) : 0;
  unsigned poll_number = 0;
  AuthSession session;
  FrameWriter writer;
  std::array<uint8_t, 8192> buffer;
  FrameReader reader(buffer.data(), buffer.size());
  bool ok = session.begin(pin.empty() ? nullptr : pin.data(), now);
  while (ok) {
    if (session.ready() && !session.polling()) {
      if (!session.current_request().empty())
        return 2;  // A finished poll must not leave a pending request.
      if (auto *result = session.poll_result())
        emit_snapshot(*result, session, refresh_on_poll != 0);
      if (poll_number == polls) {
        emit("READY", session.fingerprint(), 32);
        return 0;
      }
      ++poll_number;
      const bool refresh_names = refresh_on_poll != 0 && (poll_number == 1 || poll_number == refresh_on_poll);
      if (!session.start_poll(refresh_names))
        return 2;
    } else if (!session.ready() && session.fingerprint() != nullptr) {
      std::fputs("A fingerprint was exposed before verified device info\n", stderr);
      return 2;
    }
    MessageType type;
    std::vector<uint8_t> output;
    if (session.take_output(type, output)) {
      if (!writer.begin(type, output.data(), output.size(), payload_limit))
        return 2;
      Frame frame;
      while (writer.next(frame))
        emit("FRAME", frame.data.data(), frame.size);
    }
    std::printf("WAIT %s\n", session.current_request().c_str());
    std::fflush(stdout);
    std::string line;
    if (!std::getline(std::cin, line))
      return 0;
    std::vector<uint8_t> frame;
    if (!decode(line, frame))
      return 2;
    MessageView view{};
    const auto result = reader.feed(frame.data(), frame.size(), view);
    if (result == ReadResult::INVALID) {
      std::puts("ERROR invalid RCP frame");
      return 0;
    }
    if (result == ReadResult::COMPLETE) {
      const auto sent = session.current_request();
      ok = session.receive(view.type, view.data, view.size);
      // The reply can arrive before the transport acknowledges the final write.
      if (!sent.empty() && session.current_request(true) != sent)
        return 2;
    }
  }
  if (session.ready() || session.fingerprint() != nullptr)
    return 2;
  std::printf("ERROR %s [%s]\n", session.error(), session.current_request().c_str());
  session.reset();
  return session.current_request().empty() ? 0 : 2;
}
