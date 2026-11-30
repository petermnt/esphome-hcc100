#include "../hcc100_components/hcc100/discovery.h"

#include <cassert>
#include <iostream>

using esphome::hcc100::ControllerDiscovery;
using esphome::hcc100::matches_hcc100_advertisement;

int main() {
  assert(matches_hcc100_advertisement("HCC100", false));
  assert(matches_hcc100_advertisement("hCc100 upstairs", false));
  assert(matches_hcc100_advertisement("Renamed", true));
  assert(matches_hcc100_advertisement("", true));
  assert(!matches_hcc100_advertisement("", false));
  assert(!matches_hcc100_advertisement("HCC10", false));
  assert(!matches_hcc100_advertisement("Not HCC100", false));
  assert(!matches_hcc100_advertisement("HCC101", false));

  constexpr uint32_t window = ControllerDiscovery::LISTEN_MS;
  constexpr uint32_t quiet = ControllerDiscovery::QUIET_MS;
  constexpr ControllerDiscovery::Candidate one{0x010203040506ULL, 0};
  constexpr ControllerDiscovery::Candidate two{0x010203040507ULL, 1};
  ControllerDiscovery discovery;
  assert(!discovery.observe({}, 1));
  assert(!discovery.observe({0xFFFFFFFFFFFFULL, 0}, 1));
  assert(discovery.observe(one, 10));
  assert(discovery.take(10 + window - 1).address == 0);
  assert(!discovery.observe({one.address, 1}, 10 + window - 1));
  const auto selected = discovery.take(10 + window);
  assert(selected.address == one.address && selected.address_type == 1);
  assert(discovery.take(10 + window).address == 0);

  assert(discovery.observe(one, 10000));
  assert(!discovery.observe(two, 10001));
  assert(discovery.take(10000 + window).address == 0);
  assert(discovery.state() == ControllerDiscovery::State::MULTIPLE);
  // Hearing just one of the competing candidates still holds off selection.
  assert(!discovery.observe(one, 60000));
  discovery.expire(60000 + quiet - 1);
  assert(discovery.state() == ControllerDiscovery::State::MULTIPLE);
  discovery.expire(60000 + quiet);
  assert(discovery.state() == ControllerDiscovery::State::EMPTY);
  assert(discovery.observe(two, 60000 + quiet));
  assert(discovery.take(60000 + quiet + window).address == two.address);

  // A single report may be all the ESP32 receives after the physical press.
  // Wait long enough to check for peers, without requiring a second report.
  constexpr uint32_t near_wrap = UINT32_MAX - 1000;
  assert(discovery.observe(one, near_wrap));
  assert(discovery.take(near_wrap + window).address == one.address);
  assert(discovery.observe(two, 100));
  assert(discovery.take(100 + quiet).address == 0);  // Stale timer after a long pause.

  std::cout << "Controller advertisement matching and discovery window checks passed.\n";
}
