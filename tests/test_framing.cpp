// Native framing checks for the HCC100 RCP protocol. SPDX-License-Identifier: MIT
#include "../hcc100_components/hcc100/framing.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <vector>

using namespace esphome::hcc100;

static void round_trip(size_t limit, bool emit) {
  FrameWriter writer;
  Frame frame;
  std::vector<uint8_t> buffer(65535);
  FrameReader reader(buffer.data(), buffer.size());
  for (const size_t size : std::vector<size_t>{0, 5, limit, limit + 1, 692, 2048, 65535}) {
    std::vector<uint8_t> payload(size);
    for (size_t i = 0; i < size; ++i)
      payload[i] = static_cast<uint8_t>(i);
    for (const auto type : {MessageType::HANDSHAKE, MessageType::ENCRYPTED}) {
      assert(writer.begin(type, payload.data(), size, limit));
      assert(!writer.begin(type, payload.data(), size, limit));
      bool complete = false;
      while (writer.next(frame)) {
        assert(!complete);
        if (emit) {
          for (size_t i = 0; i < frame.size; ++i)
            std::printf("%02x", static_cast<unsigned>(frame.data[i]));
          std::putchar('\n');
        }
        MessageView result{};
        const auto status = reader.feed(frame.data.data(), frame.size, result);
        assert(status != ReadResult::INVALID);
        if (status == ReadResult::COMPLETE) {
          assert(result.type == type && result.size == size);
          assert(std::equal(payload.begin(), payload.end(), result.data));
          complete = true;
        }
      }
      assert(complete);
    }
  }
}

using Bytes = std::initializer_list<uint8_t>;

static void expect_invalid(std::initializer_list<Bytes> inputs, size_t capacity = 64) {
  std::vector<uint8_t> buffer(capacity);
  FrameReader reader(buffer.data(), capacity);
  MessageView message{};
  size_t remaining = inputs.size();
  for (auto frame : inputs) {
    const auto result = reader.feed(frame.begin(), frame.size(), message);
    --remaining;
    assert(result == (remaining == 0 ? ReadResult::INVALID : ReadResult::IN_PROGRESS));
  }
  // A damaged session remains unusable even if the next packet looks valid.
  const uint8_t single[] = {0x80, 0, 0, 0};
  assert(reader.feed(single, sizeof(single), message) == ReadResult::INVALID);
}

int main(int argc, char **argv) {
  const bool emit = argc == 2 && std::strcmp(argv[1], "--vectors") == 0;
  for (size_t limit : {4, 16, 178, 255})
    round_trip(limit, emit);
  expect_invalid({{}});
  expect_invalid({{0x80, 0, 1, 0}});
  expect_invalid({{0x80, 1, 0, 0}});
  expect_invalid({{0xC0, 0, 0, 0}});
  expect_invalid({{0x82, 0, 4, 0, 0, 3, 0, 4}});
  expect_invalid({{0x82, 0, 4, 0, 0, 2, 0, 1}}, 1);
  expect_invalid({{0x80, 0, 2, 0, 0, 0}}, 1);
  const Bytes start = {0x82, 0, 4, 10, 0, 2, 0, 1};
  expect_invalid({start, {0x84, 0, 0, 11}});             // Missing fragment.
  expect_invalid({start, {0x8C, 0, 2, 12, 0, 0}});       // Sequence gap.
  expect_invalid({start, {0x4C, 0, 2, 11, 0, 0}});       // Wrong message flags.
  expect_invalid({start, {0x8C, 0, 3, 11, 0, 0, 0}});    // More bytes than declared.
  expect_invalid({start, {0x80, 0, 0, 11}});             // Unexpected single frame.
  expect_invalid({start, {0x8C, 0, 2, 11, 0, 0}, {0x8C, 0, 0, 12}});  // Extra fragment.

  FrameWriter writer;
  const uint8_t data[] = {0};
  assert(!writer.begin(MessageType::HANDSHAKE, data, 65536, 16));
  assert(!writer.begin(MessageType::HANDSHAKE, nullptr, 1, 16));
  assert(!writer.begin(MessageType::HANDSHAKE, data, 1, 3));
  assert(!writer.begin(MessageType::HANDSHAKE, data, 1, 256));
  return 0;
}
