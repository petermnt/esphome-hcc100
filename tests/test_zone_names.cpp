#include "../hcc100_components/hcc100/zone_names.h"

#include <cassert>
#include <iostream>

using esphome::hcc100::ZoneNames;

int main() {
  ZoneNames names;
  assert(!names.known(0));
  assert(!names.assigned(0));
  assert(names.display_name(4, "HCC100") == "HCC100 Zone 5");
  assert(!names.update(8, true, "Invalid ID"));

  assert(names.update(0, true, "  Bureau étage \t"));
  assert(names.display_name(0, "Controller") == "Controller Bureau étage");
  assert(!names.update(0, true, "Bureau étage"));
  assert(!names.update(0, true, "   "));
  assert(!names.update(0, true, std::string_view("ab\0cd", 5)));
  assert(!names.update(0, true, "Bad\xC0\xAF"));
  assert(!names.update(0, true, "\xE0\x80\xAF"));
  assert(!names.update(0, true, "\xED\xA0\x80"));
  assert(!names.update(0, true, "\xF4\x90\x80\x80"));
  assert(!names.update(0, true, "\xE2\x82"));
  assert(names.display_name(0, "") == "Bureau étage");

  assert(names.update(0, false, ""));
  assert(!names.assigned(0));
  assert(names.known(0));
  assert(names.display_name(0, "") == "Bureau étage");
  assert(!names.update(0, false, "Not an active zone"));
  assert(names.update(0, true, ""));
  assert(names.display_name(0, "") == "Bureau étage");
  assert(names.update(0, true, "Nursery"));
  assert(names.update(4, true, "nursery"));
  assert(names.display_name(0, "HCC100") == "HCC100 Nursery");
  assert(names.display_name(4, "HCC100") == "HCC100 nursery (Zone 5)");
  assert(names.update(7, true, ""));
  assert(names.display_name(7, "HCC100") == "HCC100 Zone 8");
  assert(names.update(6, true, "Zone 8"));
  assert(names.display_name(7, "HCC100") == "HCC100 Zone 8 (Zone 8)");

  std::string long_label(63, 'a');
  assert(names.update(2, true, long_label + "🚪"));
  assert(names.display_name(2, "") == long_label);
  assert(names.update(2, true, std::string(60, 'a') + "🚪rest"));
  assert(names.display_name(2, "") == std::string(60, 'a') + "🚪");

  // A never-assigned slot doesn't reserve its fallback label. A formerly
  // published, unnamed slot keeps its fallback and identity through reboot.
  assert(names.update(3, true, "Zone 2"));
  assert(names.display_name(3, "") == "Zone 2");
  assert(names.update(7, false, ""));
  assert(names.known(7) && !names.assigned(7));
  assert(names.display_name(7, "") == "Zone 8 (Zone 8)");
  assert(names.update(0, false, ""));
  assert(names.display_name(4, "HCC100") == "HCC100 nursery (Zone 5)");

  auto blob = names.encode();
  assert(blob.size() <= ZoneNames::MAX_BLOB_SIZE);
  ZoneNames loaded;
  assert(loaded.decode(blob.data(), blob.size()));
  for (size_t i = 0; i < ZoneNames::ZONE_COUNT; ++i) {
    assert(loaded.known(i) == names.known(i));
    assert(loaded.assigned(i) == names.assigned(i));
    assert(loaded.display_name(i, "HCC100") == names.display_name(i, "HCC100"));
  }
  for (size_t size = 0; size != blob.size(); ++size)
    assert(!loaded.decode(blob.data(), size));
  auto broken = blob;
  broken.push_back(0);
  assert(!loaded.decode(broken.data(), broken.size()));
  broken = blob;
  ++broken[0];
  assert(!loaded.decode(broken.data(), broken.size()));
  broken = blob;
  broken[2] = 0;
  assert(!loaded.decode(broken.data(), broken.size()));
  broken = blob;
  broken[3] = 0xFF;
  assert(!loaded.decode(broken.data(), broken.size()));
  assert(loaded.encode() == blob);

  ZoneNames maximum;
  for (size_t i = 0; i < ZoneNames::ZONE_COUNT; ++i)
    maximum.update(i, true, std::string(ZoneNames::MAX_LABEL_BYTES, 'x'));
  const auto maximum_blob = maximum.encode();
  assert(maximum_blob.size() == ZoneNames::MAX_BLOB_SIZE);
  assert(loaded.decode(maximum_blob.data(), maximum_blob.size()));
  std::cout << "Zone discovery labels and cache checks passed.\n";
}
