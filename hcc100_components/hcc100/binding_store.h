#pragma once

#include <array>
#include <cstdint>

namespace esphome::hcc100 {

struct ControllerBinding {
  uint64_t address{};
  std::array<uint8_t, 32> fingerprint{};
};

enum class BindingStatus { MISSING, VALID, CORRUPT, ERROR };

// The per-MAC pin uses the original storage format shared with fixed-MAC firmware.
BindingStatus load_controller_pin(uint64_t address, std::array<uint8_t, 32> &out);
bool save_controller_pin(uint64_t address, const std::array<uint8_t, 32> &verified);

// Only MISSING permits discovery. On any other non-VALID result, out is untouched.
BindingStatus load_controller_binding(ControllerBinding &out);
// Call only after the encrypted HCC100 model check and certificate verification.
// The selected address and its fingerprint occupy a single immutable NVS record.
bool save_controller_binding(const ControllerBinding &verified);

}  // namespace esphome::hcc100
