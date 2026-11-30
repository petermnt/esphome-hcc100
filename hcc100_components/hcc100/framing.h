// Adapted from mtshare/ha-hcc100-ble v0.1.3. Copyright (c) 2026 mtshare.
// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace esphome::hcc100 {

enum class MessageType : uint8_t { HANDSHAKE = 0x40, ENCRYPTED = 0x80 };
enum class ReadResult { IN_PROGRESS, COMPLETE, INVALID };

struct MessageView {
  MessageType type;
  const uint8_t *data;
  size_t size;
};

// Provide a reassembly buffer for the session. A completed message view is
// valid until the next feed(). After INVALID, start a fresh session.
class FrameReader {
 public:
  FrameReader(uint8_t *buffer, size_t capacity) : buffer_(buffer), capacity_(capacity) {}
  ReadResult feed(const uint8_t *frame, size_t size, MessageView &message);

 private:
  ReadResult invalidate();
  uint8_t *buffer_;
  size_t capacity_;
  size_t received_size_{0};
  uint16_t expected_size_{0};
  uint16_t remaining_fragments_{0};
  int next_sequence_{-1};
  MessageType type_{MessageType::HANDSHAKE};
  bool fragmented_{false};
  bool invalid_{false};
};

struct Frame {
  std::array<uint8_t, 4 + 255> data{};
  size_t size{0};
};

// One writer per session. The caller owns payload until the last frame is
// produced. Pull frames as the Bluetooth transport becomes ready to send.
class FrameWriter {
 public:
  bool begin(MessageType type, const uint8_t *payload, size_t size, size_t payload_limit);
  bool next(Frame &frame);

 private:
  enum class Phase { IDLE, SINGLE, START, DATA, END };
  Phase phase_{Phase::IDLE};
  MessageType type_{MessageType::HANDSHAKE};
  const uint8_t *payload_{nullptr};
  size_t size_{0};
  size_t offset_{0};
  size_t limit_{0};
  uint8_t sequence_{0};
};

}  // namespace esphome::hcc100
