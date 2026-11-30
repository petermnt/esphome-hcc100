// Test adapter: exchange synthetic RCP frames with the upstream Python peer over stdio.
#include "auth_session.h"
#include "framing.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace esphome::hcc100;

static bool decode(const std::string &hex, std::vector<uint8_t> &bytes) {
  if (hex.size() % 2 != 0)
    return false;
  bytes.clear();
  for (size_t i = 0; i < hex.size(); i += 2) {
    const auto nibble = [](char c) {
      if (c >= '0' && c <= '9')
        return c - '0';
      return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    };
    const int high = nibble(hex[i]), low = nibble(hex[i + 1]);
    if (high < 0 || low < 0)
      return false;
    bytes.push_back(static_cast<uint8_t>((high << 4) | low));
  }
  return true;
}

static void emit(const char *label, const uint8_t *data, size_t size) {
  std::printf("%s ", label);
  for (size_t i = 0; i < size; ++i)
    std::printf("%02x", static_cast<unsigned>(data[i]));
  std::putchar('\n');
}

int main(int argc, char **argv) {
  if (argc != 4)
    return 2;
  std::vector<uint8_t> pin;
  if (std::string(argv[1]) != "-" && (!decode(argv[1], pin) || pin.size() != 32))
    return 2;
  const auto now = std::strtoll(argv[2], nullptr, 10);
  const auto payload_limit = static_cast<size_t>(std::strtoul(argv[3], nullptr, 10));
  AuthSession session;
  FrameWriter writer;
  std::array<uint8_t, 8192> buffer;
  FrameReader reader(buffer.data(), buffer.size());
  bool ok = session.begin(pin.empty() ? nullptr : pin.data(), now);
  while (ok) {
    if (session.ready()) {
      emit("READY", session.fingerprint(), 32);
      return 0;
    }
    if (session.fingerprint() != nullptr) {
      std::fputs("A fingerprint was exposed before verified device info\n", stderr);
      return 2;
    }
    MessageType type;
    std::vector<uint8_t> output;
    if (session.take_output(type, output)) {
      if (!writer.begin(type, output.data(), output.size(), payload_limit))
        return 2;
      Frame frame;
      while (writer.next(frame))
        emit("FRAME", frame.data.data(), frame.size);
    }
    std::puts("WAIT");
    std::fflush(stdout);
    std::string line;
    if (!std::getline(std::cin, line))
      return 0;
    std::vector<uint8_t> frame;
    if (!decode(line, frame))
      return 2;
    MessageView view{};
    const auto result = reader.feed(frame.data(), frame.size(), view);
    if (result == ReadResult::INVALID) {
      std::puts("ERROR invalid RCP frame");
      return 0;
    }
    if (result == ReadResult::COMPLETE)
      ok = session.receive(view.type, view.data, view.size);
  }
  if (session.ready() || session.fingerprint() != nullptr)
    return 2;
  std::printf("ERROR %s\n", session.error());
  return 0;
}
