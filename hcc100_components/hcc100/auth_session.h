// Adapted from mtshare/ha-hcc100-ble v0.1.3. Copyright (c) 2026 mtshare.
// SPDX-License-Identifier: MIT
#pragma once

#include "auth_crypto.h"
#include "framing.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace esphome::hcc100 {

// One instance per BLE session. The transport supplies complete, ordered messages
// and must discard the session on a write failure, disconnect or timeout.
class AuthSession {
 public:
  static constexpr size_t MAX_MESSAGE_SIZE = 4096;

  bool begin(const uint8_t *expected_sha256_or_null, int64_t now_epoch_seconds);
  bool receive(MessageType type, const uint8_t *data, size_t size);
  bool take_output(MessageType &type, std::vector<uint8_t> &payload);
  bool ready() const { return phase_ == Phase::READY; }
  // Enrollment must persist this fingerprint only after the encrypted model check.
  const uint8_t *fingerprint() const { return ready() ? crypto_.fingerprint() : nullptr; }
  const char *error() const { return error_; }
  void reset();

 private:
  enum class Phase { IDLE, DEVICE_HELLO, CONFIRMATION, MODEL_RESPONSE, READY, FAILED };
  bool fail(const char *reason);
  bool accept_model_response(const uint8_t *data, size_t size);

  AuthCrypto crypto_;
  Phase phase_{Phase::IDLE};
  std::array<uint8_t, 32> expected_pin_{};
  bool has_pin_{false};
  int64_t now_{0};
  MessageType output_type_{MessageType::HANDSHAKE};
  std::vector<uint8_t> output_;
  uint8_t model_reply_count_{0};
  bool saw_model_{false};
  const char *error_{nullptr};
};

}  // namespace esphome::hcc100
