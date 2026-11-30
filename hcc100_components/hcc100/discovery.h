#pragma once

#include <cstdint>
#include <string_view>

namespace esphome::hcc100 {

bool matches_hcc100_advertisement(std::string_view name, bool has_hcc100_service);

// Tracks distinct matching addresses during a physical discovery attempt.
// Only the first address and its advertised BLE address type need to be retained.
class ControllerDiscovery {
 public:
  enum class State { EMPTY, LISTENING, MULTIPLE };
  struct Candidate {
    uint64_t address{};
    uint8_t address_type{};
  };
  static constexpr uint32_t LISTEN_MS = 3000;
  static constexpr uint32_t QUIET_MS = 60000;

  State state() const { return state_; }
  void expire(uint32_t now);
  // Returns true when the caller should start a new LISTEN_MS timeout.
  bool observe(Candidate candidate, uint32_t now);
  Candidate take(uint32_t now);

 private:
  State state_{State::EMPTY};
  Candidate candidate_{};
  uint32_t started_at_{};
  uint32_t last_seen_{};
};

}  // namespace esphome::hcc100
