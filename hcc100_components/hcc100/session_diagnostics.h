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

// ESP-IDF reports RSSI in dBm and supervision timeout in units of 10 ms.
float connected_rssi_dbm(bool success, int8_t rssi);
float supervision_timeout_ms(uint16_t units);

class SessionDiagnostics {
 public:
  bool active() const { return started_ms_.has_value(); }
  void begin(uint64_t now_ms) {
    started_ms_ = now_ms;
    polls_ = 0;
    failed_write_.reset();
  }
  uint32_t poll_completed() { return ++polls_; }
  void write_started(uint32_t now_ms) {
    write_started_ms_ = now_ms;
    saw_rx_ = false;
  }
  void write_notification() { saw_rx_ = true; }
  // Bluedroid can fail a pending write before it reports the underlying link loss.
  void write_failed(uint64_t now_ms, uint16_t status);
  // Freeze the first cause. A local error can trigger several subsequent BLE events.
  bool finish(uint64_t now_ms, const char *reason, const std::string &request, DisconnectRecord &record);

 private:
  struct WriteFailure {
    uint64_t at_ms;
    uint32_t elapsed_ms;
    uint16_t status;
    bool saw_rx;
  };
  std::optional<WriteFailure> failed_write_;
  uint32_t write_started_ms_{};
  bool saw_rx_{};
  std::optional<uint64_t> started_ms_;
  uint32_t polls_{};
};

}  // namespace esphome::hcc100
