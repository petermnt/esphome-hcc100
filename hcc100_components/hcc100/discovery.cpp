#include "discovery.h"

namespace esphome::hcc100 {

bool matches_hcc100_advertisement(std::string_view name, bool has_hcc100_service) {
  if (has_hcc100_service)
    return true;
  constexpr std::string_view prefix = "HCC100";
  if (name.size() < prefix.size())
    return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    const char c = name[i];
    if ((c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c) != prefix[i])
      return false;
  }
  return true;
}

void ControllerDiscovery::expire(uint32_t now) {
  // A blocked main loop or suspended scan must not promote an old sighting.
  if ((state_ == State::LISTENING && now - last_seen_ >= 2 * LISTEN_MS) ||
      (state_ == State::MULTIPLE && now - last_seen_ >= QUIET_MS))
    *this = {};
}

bool ControllerDiscovery::observe(Candidate candidate, uint32_t now) {
  if (candidate.address == 0 || candidate.address >= 0xFFFFFFFFFFFFULL)
    return false;
  expire(now);
  last_seen_ = now;
  if (state_ == State::EMPTY) {
    candidate_ = candidate;
    started_at_ = now;
    state_ = State::LISTENING;
    return true;
  }
  if (state_ == State::LISTENING) {
    if (candidate.address == candidate_.address)
      candidate_ = candidate;
    else
      state_ = State::MULTIPLE;
  }
  return false;
}

ControllerDiscovery::Candidate ControllerDiscovery::take(uint32_t now) {
  expire(now);
  if (state_ != State::LISTENING || now - started_at_ < LISTEN_MS)
    return {};
  const Candidate selected = candidate_;
  *this = {};
  return selected;
}

}  // namespace esphome::hcc100
