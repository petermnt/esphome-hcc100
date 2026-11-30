#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace esphome::hcc100 {

// Cache only data read from the controller. Prefixes and deduplication are
// computed at display time, so firmware configuration can change independently.
class ZoneNames {
 public:
  static constexpr size_t ZONE_COUNT = 8;
  static constexpr size_t MAX_LABEL_BYTES = 64;
  static constexpr size_t MAX_BLOB_SIZE = 3 + ZONE_COUNT * (1 + MAX_LABEL_BYTES);

  // Slots are zero-based. Empty or unusable reports do not erase known labels.
  bool update(size_t slot, bool assigned, std::string_view reported_name);
  bool assigned(size_t slot) const;
  bool known(size_t slot) const;
  std::string display_name(size_t slot, std::string_view controller_name) const;

  std::vector<uint8_t> encode() const;
  bool decode(const uint8_t *data, size_t size);

 private:
  uint8_t assigned_mask_{};
  uint8_t known_mask_{};
  std::array<std::string, ZONE_COUNT> labels_;
};

}  // namespace esphome::hcc100
