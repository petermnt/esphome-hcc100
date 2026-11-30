#include "zone_names.h"

#include <algorithm>
#include <utility>

namespace esphome::hcc100 {
namespace {
constexpr uint8_t FORMAT_VERSION = 1;

// Leave enough room for full UTF-8 characters at the storage limit. Reject
// invalid encodings and embedded control characters anywhere in a report.
std::string_view clean_label(std::string_view input) {
  const size_t first = input.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos)
    return {};
  input = input.substr(first, input.find_last_not_of(" \t\r\n") - first + 1);

  size_t kept = 0;
  for (size_t pos = 0; pos < input.size();) {
    const auto lead = static_cast<uint8_t>(input[pos++]);
    uint32_t codepoint = lead;
    unsigned continuation_count = 0;
    if (lead >= 0xF0 && lead <= 0xF4) {
      continuation_count = 3;
      codepoint &= 0x07;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
      continuation_count = 2;
      codepoint &= 0x0F;
    } else if (lead >= 0xC2 && lead <= 0xDF) {
      continuation_count = 1;
      codepoint &= 0x1F;
    } else if (lead >= 0x80) {
      return {};
    }
    for (unsigned i = 0; i < continuation_count; ++i) {
      if (pos == input.size())
        return {};
      const auto byte = static_cast<uint8_t>(input[pos++]);
      if ((byte & 0xC0) != 0x80)
        return {};
      codepoint = (codepoint << 6) | (byte & 0x3F);
    }
    if ((continuation_count == 2 && codepoint < 0x800) || (continuation_count == 3 && codepoint < 0x10000) ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF) || codepoint > 0x10FFFF ||
        codepoint < 0x20 || (codepoint >= 0x7F && codepoint <= 0x9F))
      return {};
    if (pos <= ZoneNames::MAX_LABEL_BYTES)
      kept = pos;
  }
  input = input.substr(0, kept);
  return input.substr(0, input.find_last_not_of(' ') + 1);
}

bool same_name(std::string_view left, std::string_view right) {
  auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : static_cast<int>(c); };
  return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(),
                                                   [&](char a, char b) { return fold(a) == fold(b); });
}
}  // namespace

bool ZoneNames::assigned(size_t slot) const {
  return slot < ZONE_COUNT && (assigned_mask_ & (1U << slot));
}

bool ZoneNames::known(size_t slot) const {
  return slot < ZONE_COUNT && (known_mask_ & (1U << slot));
}

bool ZoneNames::update(size_t slot, bool is_assigned, std::string_view reported_name) {
  if (slot >= ZONE_COUNT)
    return false;
  const auto bit = static_cast<uint8_t>(1U << slot);
  bool changed = assigned(slot) != is_assigned;
  if (is_assigned) {
    assigned_mask_ |= bit;
    known_mask_ |= bit;
    const auto label = clean_label(reported_name);
    if (!label.empty() && label != labels_[slot]) {
      labels_[slot].assign(label.data(), label.size());
      changed = true;
    }
  } else {
    assigned_mask_ &= static_cast<uint8_t>(~bit);
  }
  return changed;
}

std::string ZoneNames::display_name(size_t slot, std::string_view controller_name) const {
  if (slot >= ZONE_COUNT)
    return {};
  // Resolve in fixed ZoneID order. A later room gets a suffix if it reuses
  // another room's label. These labels never contribute to registry identity.
  std::array<std::string, ZONE_COUNT> names;
  for (size_t i = 0; i <= slot; ++i) {
    if (i != slot && !known(i))
      continue;
    std::string zone_number = "Zone " + std::to_string(i + 1);
    std::string name = !labels_[i].empty() ? labels_[i] : zone_number;
    auto first = names.begin();
    auto last = first + i;
    while (std::any_of(first, last, [&](const auto &previous) { return same_name(name, previous); }))
      name += " (" + zone_number + ")";
    names[i] = std::move(name);
  }
  return controller_name.empty() ? names[slot] : std::string(controller_name) + " " + names[slot];
}

std::vector<uint8_t> ZoneNames::encode() const {
  std::vector<uint8_t> data{FORMAT_VERSION, assigned_mask_, known_mask_};
  for (const auto &label : labels_) {
    data.push_back(static_cast<uint8_t>(label.size()));
    data.insert(data.end(), label.begin(), label.end());
  }
  return data;
}

bool ZoneNames::decode(const uint8_t *data, size_t size) {
  if (data == nullptr || size < 3 + ZONE_COUNT || size > MAX_BLOB_SIZE || data[0] != FORMAT_VERSION)
    return false;
  ZoneNames next;
  next.assigned_mask_ = data[1];
  next.known_mask_ = data[2];
  if ((next.assigned_mask_ & ~next.known_mask_) != 0)
    return false;
  size_t offset = 3;
  for (size_t i = 0; i < ZONE_COUNT; ++i) {
    if (offset == size)
      return false;
    size_t length = data[offset++];
    if (length > MAX_LABEL_BYTES || length > size - offset)
      return false;
    std::string_view value(reinterpret_cast<const char *>(data + offset), length);
    if ((!value.empty() && !next.known(i)) || clean_label(value) != value)
      return false;
    next.labels_[i].assign(value.data(), value.size());
    offset += length;
  }
  if (offset != size)
    return false;
  *this = std::move(next);
  return true;
}

}  // namespace esphome::hcc100
