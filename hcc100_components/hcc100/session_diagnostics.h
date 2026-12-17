#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace esphome::hcc100 {

// One fixed-size NVS record per controller. Change the namespace for a new layout.
struct DisconnectRecord {
  uint32_t duration_s{};
  uint32_t polls{};
  char reason[96]{};
  char request[64]{};

  bool load(const char *key);
  bool save(const char *key) const;
};

std::string ble_disconnect_reason(uint16_t code);

class SessionDiagnostics {
 public:
  bool active() const { return started_ms_.has_value(); }
  void begin(uint64_t now_ms) {
    started_ms_ = now_ms;
    polls_ = 0;
  }
  uint32_t poll_completed() { return ++polls_; }
  // Freeze the first cause. A local error can trigger several subsequent BLE events.
  bool finish(uint64_t now_ms, const char *reason, const std::string &request, DisconnectRecord &record);

 private:
  std::optional<uint64_t> started_ms_;
  uint32_t polls_{};
};

}  // namespace esphome::hcc100
