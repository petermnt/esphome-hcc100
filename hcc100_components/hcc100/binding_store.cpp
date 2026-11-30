#include "binding_store.h"

#include <algorithm>
#include <cstdio>
#include <nvs.h>

namespace esphome::hcc100 {
namespace {
constexpr char NVS_NAMESPACE[] = "hcc100";
constexpr char BINDING_KEY[] = "auto_binding";
constexpr uint8_t VERSION = 1;
constexpr size_t MAC_BYTES = 6;
using Record = std::array<uint8_t, 1 + MAC_BYTES + 32>;

bool valid_address(uint64_t address) { return address != 0 && address < 0xFFFFFFFFFFFFULL; }

Record encode(const ControllerBinding &binding) {
  Record record{VERSION};
  for (size_t i = 0; i < MAC_BYTES; ++i)
    record[MAC_BYTES - i] = static_cast<uint8_t>(binding.address >> (i * 8));
  std::copy(binding.fingerprint.begin(), binding.fingerprint.end(), record.begin() + 1 + MAC_BYTES);
  return record;
}

template<size_t N> BindingStatus read_blob(nvs_handle_t handle, const char *key, std::array<uint8_t, N> &out) {
  nvs_type_t type;
  auto err = nvs_find_key(handle, key, &type);
  if (err == ESP_ERR_NVS_NOT_FOUND)
    return BindingStatus::MISSING;
  if (err != ESP_OK)
    return BindingStatus::ERROR;
  if (type != NVS_TYPE_BLOB)
    return BindingStatus::CORRUPT;
  size_t size = out.size();
  err = nvs_get_blob(handle, key, out.data(), &size);
  if (err == ESP_ERR_NVS_INVALID_LENGTH || (err == ESP_OK && size != out.size()))
    return BindingStatus::CORRUPT;
  return err == ESP_OK ? BindingStatus::VALID : BindingStatus::ERROR;
}

BindingStatus read_binding(nvs_handle_t handle, ControllerBinding &out) {
  Record record;
  auto status = read_blob(handle, BINDING_KEY, record);
  if (status != BindingStatus::VALID)
    return status;
  uint64_t address = 0;
  for (size_t i = 1; i <= MAC_BYTES; ++i)
    address = (address << 8) | record[i];
  if (record[0] != VERSION || !valid_address(address))
    return BindingStatus::CORRUPT;
  out.address = address;
  std::copy(record.begin() + 1 + MAC_BYTES, record.end(), out.fingerprint.begin());
  return BindingStatus::VALID;
}

void format_pin_key(uint64_t address, char (&key)[13]) {
  std::snprintf(key, sizeof(key), "%012llx", static_cast<unsigned long long>(address));
}

BindingStatus check_pin(nvs_handle_t handle, const ControllerBinding &binding, const char *key) {
  std::array<uint8_t, 32> pin;
  auto status = read_blob(handle, key, pin);
  if (status == BindingStatus::VALID && pin != binding.fingerprint)
    return BindingStatus::CORRUPT;
  return status;
}

template<size_t N> bool write_blob(nvs_handle_t handle, const char *key, const std::array<uint8_t, N> &value) {
  return nvs_set_blob(handle, key, value.data(), value.size()) == ESP_OK && nvs_commit(handle) == ESP_OK;
}

bool ensure_pin(nvs_handle_t handle, const ControllerBinding &binding) {
  char key[13];
  format_pin_key(binding.address, key);
  const auto status = check_pin(handle, binding, key);
  if (status == BindingStatus::MISSING)
    return write_blob(handle, key, binding.fingerprint);
  return status == BindingStatus::VALID;
}

bool save(nvs_handle_t handle, const ControllerBinding &verified) {
  ControllerBinding old;
  const auto status = read_binding(handle, old);
  if (status == BindingStatus::VALID) {
    if (old.address != verified.address || old.fingerprint != verified.fingerprint)
      return false;
  } else if (status != BindingStatus::MISSING) {
    return false;
  }

  // Keep the per-MAC pin usable by explicit-MAC configs and older firmware.
  // If power is lost here, a retry checks the saved pin before completing enrollment.
  if (!ensure_pin(handle, verified))
    return false;
  return status == BindingStatus::VALID || write_blob(handle, BINDING_KEY, encode(verified));
}

template<typename Operation> BindingStatus read_store(Operation read) {
  nvs_handle_t handle;
  auto err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
  if (err == ESP_ERR_NVS_NOT_FOUND)
    return BindingStatus::MISSING;
  if (err != ESP_OK)
    return BindingStatus::ERROR;
  const auto status = read(handle);
  nvs_close(handle);
  return status;
}

template<typename Operation> bool write_store(uint64_t address, Operation write) {
  nvs_handle_t handle;
  if (!valid_address(address) || nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    return false;
  const bool ok = write(handle);
  nvs_close(handle);
  return ok;
}
}  // namespace

BindingStatus load_controller_pin(uint64_t address, std::array<uint8_t, 32> &out) {
  if (!valid_address(address))
    return BindingStatus::CORRUPT;
  char key[13];
  format_pin_key(address, key);
  return read_store([&](nvs_handle_t handle) {
    std::array<uint8_t, 32> pin;
    auto status = read_blob(handle, key, pin);
    if (status == BindingStatus::VALID)
      out = pin;
    return status;
  });
}

bool save_controller_pin(uint64_t address, const std::array<uint8_t, 32> &verified) {
  return write_store(address, [&](nvs_handle_t handle) { return ensure_pin(handle, {address, verified}); });
}

BindingStatus load_controller_binding(ControllerBinding &out) {
  return read_store([&](nvs_handle_t handle) {
    ControllerBinding binding;
    auto status = read_binding(handle, binding);
    if (status != BindingStatus::VALID)
      return status;
    char key[13];
    format_pin_key(binding.address, key);
    auto pin_status = check_pin(handle, binding, key);
    if (pin_status != BindingStatus::MISSING && pin_status != BindingStatus::VALID)
      return pin_status;
    out = binding;
    return BindingStatus::VALID;
  });
}

bool save_controller_binding(const ControllerBinding &verified) {
  return write_store(verified.address, [&](nvs_handle_t handle) { return save(handle, verified); });
}

}  // namespace esphome::hcc100
