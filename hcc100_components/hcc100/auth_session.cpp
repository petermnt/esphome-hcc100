// Adapted from mtshare/ha-hcc100-ble v0.1.3. Copyright (c) 2026 mtshare.
// SPDX-License-Identifier: MIT
#include "auth_session.h"

#include <ArduinoJson.h>
#include <algorithm>
#include <cstring>
#include <string_view>

namespace esphome::hcc100 {
namespace {
constexpr uint8_t CLIENT_HELLO[]{0x02, 0x00, 0xDE, 0xBA, 0x7E};
constexpr char GET_DEVICE_INFO[] = R"({"Session":"WickAppDIY","Cfg":[{"Cmd":"GetDeviceInfo"}]})";
constexpr uint8_t MAX_MODEL_REPLIES = 32;

// ArduinoJson stops at the end of an object so it can read streams of documents.
// An HCC100 message must contain exactly one document, with optional padding.
struct JsonInput {
  const uint8_t *cursor;
  const uint8_t *end;
  int read() { return cursor == end ? -1 : *cursor++; }
};

bool is_text(JsonVariantConst value, std::string_view expected) {
  const JsonString text = value.as<JsonString>();
  return !text.isNull() && std::string_view(text.c_str(), text.size()) == expected;
}

bool is_json_space(uint8_t byte) {
  return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r';
}
}  // namespace

void AuthSession::reset() {
  crypto_.reset();
  phase_ = Phase::IDLE;
  has_pin_ = false;
  expected_pin_.fill(0);
  now_ = 0;
  output_.clear();
  model_reply_count_ = 0;
  saw_model_ = false;
  error_ = nullptr;
}

bool AuthSession::fail(const char *reason) {
  reset();
  phase_ = Phase::FAILED;
  error_ = reason;
  return false;
}

bool AuthSession::begin(const uint8_t *expected_sha256_or_null, int64_t now_epoch_seconds) {
  reset();
  has_pin_ = expected_sha256_or_null != nullptr;
  if (has_pin_)
    std::copy_n(expected_sha256_or_null, expected_pin_.size(), expected_pin_.begin());
  now_ = now_epoch_seconds;
  output_type_ = MessageType::HANDSHAKE;
  output_.assign(CLIENT_HELLO, CLIENT_HELLO + sizeof(CLIENT_HELLO));
  phase_ = Phase::DEVICE_HELLO;
  return true;
}

bool AuthSession::take_output(MessageType &type, std::vector<uint8_t> &payload) {
  if (output_.empty())
    return false;
  type = output_type_;
  payload.swap(output_);
  output_.clear();
  return true;
}

bool AuthSession::receive(MessageType type, const uint8_t *data, size_t size) {
  if (phase_ == Phase::FAILED)
    return false;
  if (data == nullptr || size == 0 || size > MAX_MESSAGE_SIZE)
    return fail("Invalid authentication message size");
  if (!output_.empty())
    return fail("Unexpected response before authentication request");
  switch (phase_) {
    case Phase::DEVICE_HELLO: {
      if (type != MessageType::HANDSHAKE)
        return fail("Expected controller hello");
      std::array<uint8_t, 80> response;
      if (!crypto_.start(data, size, has_pin_ ? expected_pin_.data() : nullptr, now_, response))
        return fail(crypto_.error());
      output_type_ = MessageType::HANDSHAKE;
      output_.assign(response.begin(), response.end());
      phase_ = Phase::CONFIRMATION;
      return true;
    }
    case Phase::CONFIRMATION: {
      constexpr uint8_t prefix[]{0, 0, 0, 32};
      if (type != MessageType::HANDSHAKE || size != 36 || std::memcmp(data, prefix, sizeof(prefix)) != 0)
        return fail("Invalid handshake confirmation");
      // This opaque confirmation occupies the first 32 bytes of the shared
      // bidirectional CTR stream. The subsequent encrypted read verifies the peer.
      std::array<uint8_t, 32> confirmation;
      std::copy_n(data + sizeof(prefix), confirmation.size(), confirmation.begin());
      if (!crypto_.transform(confirmation.data(), confirmation.size()))
        return fail(crypto_.error());
      output_type_ = MessageType::ENCRYPTED;
      output_.assign(GET_DEVICE_INFO, GET_DEVICE_INFO + sizeof(GET_DEVICE_INFO) - 1);
      if (!crypto_.transform(output_.data(), output_.size()))
        return fail(crypto_.error());
      phase_ = Phase::MODEL_RESPONSE;
      return true;
    }
    case Phase::MODEL_RESPONSE:
      if (type != MessageType::ENCRYPTED)
        return fail("Expected an encrypted DeviceInfo response");
      return accept_model_response(data, size);
    default:
      return fail("Unexpected authentication message");
  }
}

bool AuthSession::accept_model_response(const uint8_t *data, size_t size) {
  std::vector<uint8_t> plain(data, data + size);
  if (!crypto_.transform(plain.data(), plain.size()))
    return fail(crypto_.error());
  while (!plain.empty() && plain.back() == 0)
    plain.pop_back();
  if (plain.empty())
    return fail("Empty DeviceInfo response");

  JsonInput input{plain.data(), plain.data() + plain.size()};
  JsonDocument doc;
  if (deserializeJson(doc, input) || !std::all_of(input.cursor, input.end, is_json_space))
    return fail("Invalid DeviceInfo JSON");
  if (!is_text(doc["Session"], "WickAppDIY") || !doc["Cfg"].is<JsonArrayConst>())
    return fail("Unexpected DeviceInfo envelope");

  bool complete = false;
  for (JsonVariantConst item : doc["Cfg"].as<JsonArrayConst>()) {
    if (complete || !item.is<JsonObjectConst>())
      return fail("Invalid DeviceInfo command sequence");
    if (is_text(item["Cmd"], "DeviceInfo")) {
      if (!is_text(item["Model"], "HCC100"))
        return fail("Controller model mismatch");
      saw_model_ = true;
    } else if (is_text(item["Cmd"], "Error")) {
      return fail("Controller rejected DeviceInfo request");
    } else if (is_text(item["Cmd"], "Complete")) {
      complete = true;
    }
  }
  if (complete) {
    if (!saw_model_)
      return fail("Missing authenticated HCC100 model");
    phase_ = Phase::READY;
  } else if (++model_reply_count_ >= MAX_MODEL_REPLIES) {
    return fail("DeviceInfo response did not complete");
  }
  return true;
}

}  // namespace esphome::hcc100
