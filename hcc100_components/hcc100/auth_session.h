// Adapted from mtshare/ha-hcc100-ble v0.1.3. Copyright (c) 2026 mtshare.
// SPDX-License-Identifier: MIT
#pragma once

#include "auth_crypto.h"
#include "framing.h"
#include "polling.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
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
  bool ready() const { return phase_ == Phase::READY || polling(); }
  bool start_poll(bool refresh_names = false);
  bool polling() const { return phase_ == Phase::POLLING; }
  // A notification can advance the parser before the last GATT write is acknowledged.
  // Describe the request handed to the transport, never the one still queued.
  std::string current_request(bool awaiting_ack = false) const {
    return polling() || phase_ == Phase::FAILED || awaiting_ack ? sent_request_.describe() : std::string{};
  }
  const PollSnapshot *poll_result() const { return phase_ == Phase::READY ? poll_.result() : nullptr; }
  // Latest GetName values, including unassigned slots; absent values have no synthetic display name.
  const auto &controller_zone_names() const { return poll_.controller_zone_names(); }
  bool zone_names_rejected() const { return poll_.zone_names_rejected(); }
  const std::string &firmware() const { return firmware_; }
  // Enrollment must persist this fingerprint only after the encrypted model check.
  const uint8_t *fingerprint() const { return ready() ? crypto_.fingerprint() : nullptr; }
  const char *error() const { return error_; }
  void reset();

 private:
  enum class Phase { IDLE, DEVICE_HELLO, CONFIRMATION, MODEL_RESPONSE, READY, POLLING, FAILED };
  bool fail(const char *reason);
  bool queue_poll_request();
  bool accept_application_response(const uint8_t *data, size_t size);

  AuthCrypto crypto_;
  Phase phase_{Phase::IDLE};
  std::array<uint8_t, 32> expected_pin_{};
  bool has_pin_{false};
  int64_t now_{0};
  MessageType output_type_{MessageType::HANDSHAKE};
  std::vector<uint8_t> output_;
  ZonePoll poll_;
  ZonePoll::Request sent_request_{};
  std::string firmware_;
  uint8_t reply_count_{0};
  bool saw_model_{false};
  const char *error_{nullptr};
};

}  // namespace esphome::hcc100
