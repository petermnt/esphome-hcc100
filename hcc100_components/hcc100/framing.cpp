// Adapted from mtshare/ha-hcc100-ble v0.1.3. Copyright (c) 2026 mtshare.
// SPDX-License-Identifier: MIT
#include "framing.h"

#include <algorithm>
#include <cstring>

namespace esphome::hcc100 {
namespace {
constexpr uint8_t SINGLE = 0x00;
constexpr uint8_t START = 0x02;
constexpr uint8_t DATA = 0x0C;
constexpr uint8_t END = 0x04;
constexpr size_t HEADER_SIZE = 4;

bool valid_type(MessageType type) {
  return type == MessageType::HANDSHAKE || type == MessageType::ENCRYPTED;
}

uint16_t read_u16(const uint8_t *bytes) {
  return static_cast<uint16_t>((bytes[0] << 8) | bytes[1]);
}

void write_u16(uint8_t *bytes, size_t value) {
  bytes[0] = static_cast<uint8_t>(value >> 8);
  bytes[1] = static_cast<uint8_t>(value);
}
}  // namespace

ReadResult FrameReader::invalidate() {
  invalid_ = true;
  return ReadResult::INVALID;
}

ReadResult FrameReader::feed(const uint8_t *frame, size_t size, MessageView &message) {
  if (invalid_ || frame == nullptr || size < HEADER_SIZE || size != HEADER_SIZE + frame[2] || frame[1] != 0)
    return invalidate();

  if (next_sequence_ >= 0 && frame[3] != next_sequence_)
    return invalidate();
  next_sequence_ = static_cast<uint8_t>(frame[3] + 1);

  const auto type = static_cast<MessageType>(frame[0] & 0xC0);
  if (!valid_type(type))
    return invalidate();
  const size_t length = frame[2];
  const uint8_t *payload = frame + HEADER_SIZE;

  switch (frame[0] & 0x0E) {
    case SINGLE:
      if (fragmented_ || length > capacity_ || (length != 0 && buffer_ == nullptr))
        return invalidate();
      if (length != 0)
        std::memcpy(buffer_, payload, length);
      message = {type, buffer_, length};
      return ReadResult::COMPLETE;

    case START:
      if (fragmented_ || length != 4 || buffer_ == nullptr)
        return invalidate();
      expected_size_ = read_u16(payload);
      remaining_fragments_ = read_u16(payload + 2);
      if (expected_size_ > capacity_ || remaining_fragments_ == 0 || remaining_fragments_ > expected_size_)
        return invalidate();
      received_size_ = 0;
      type_ = type;
      fragmented_ = true;
      return ReadResult::IN_PROGRESS;

    case DATA:
      if (!fragmented_ || type != type_ || remaining_fragments_ == 0 || length > expected_size_ - received_size_)
        return invalidate();
      if (length != 0)
        std::memcpy(buffer_ + received_size_, payload, length);
      received_size_ += length;
      --remaining_fragments_;
      return ReadResult::IN_PROGRESS;

    case END:
      if (!fragmented_ || type != type_ || length != 0 || remaining_fragments_ != 0 || received_size_ != expected_size_)
        return invalidate();
      fragmented_ = false;
      message = {type_, buffer_, received_size_};
      return ReadResult::COMPLETE;

    default:
      return invalidate();
  }
}

bool FrameWriter::begin(MessageType type, const uint8_t *payload, size_t size, size_t payload_limit) {
  if (phase_ != Phase::IDLE || !valid_type(type) || size > 0xFFFF || (size != 0 && payload == nullptr) ||
      payload_limit < 4 || payload_limit > 255)
    return false;
  type_ = type;
  payload_ = payload;
  size_ = size;
  offset_ = 0;
  limit_ = payload_limit;
  phase_ = size <= limit_ ? Phase::SINGLE : Phase::START;
  return true;
}

bool FrameWriter::next(Frame &frame) {
  uint8_t kind;
  size_t length = 0;
  uint8_t *out = frame.data.data() + HEADER_SIZE;
  switch (phase_) {
    case Phase::IDLE:
      return false;
    case Phase::SINGLE:
      kind = SINGLE;
      length = size_;
      if (length != 0)
        std::memcpy(out, payload_, length);
      phase_ = Phase::IDLE;
      break;
    case Phase::START:
      kind = START;
      length = 4;
      write_u16(out, size_);
      write_u16(out + 2, (size_ + limit_ - 1) / limit_);
      phase_ = Phase::DATA;
      break;
    case Phase::DATA:
      kind = DATA;
      length = std::min(size_ - offset_, limit_);
      std::memcpy(out, payload_ + offset_, length);
      offset_ += length;
      if (offset_ == size_)
        phase_ = Phase::END;
      break;
    case Phase::END:
      kind = END;
      phase_ = Phase::IDLE;
      break;
    default:
      return false;
  }
  frame.data[0] = static_cast<uint8_t>(type_) | kind;
  frame.data[1] = 0;
  frame.data[2] = static_cast<uint8_t>(length);
  frame.data[3] = sequence_++;
  frame.size = HEADER_SIZE + length;
  return true;
}

}  // namespace esphome::hcc100
