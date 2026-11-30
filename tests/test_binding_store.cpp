#include "../hcc100_components/hcc100/binding_store.h"
#include <nvs.h>

#include <algorithm>
#include <cassert>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

using namespace esphome::hcc100;

struct Entry {
  nvs_type_t type;
  std::vector<uint8_t> value;
};

struct FakeNvs {
  std::map<std::string, Entry> saved, pending;
  unsigned sets{}, commits{}, fail_set{}, fail_commit{};
  bool fail_open{}, fail_read{}, persist_on_set{}, open{};
} flash;

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out) {
  assert(!flash.open && std::strcmp(name, "hcc100") == 0);
  if (flash.fail_open)
    return ESP_FAIL;
  if (mode == NVS_READONLY && flash.saved.empty())
    return ESP_ERR_NVS_NOT_FOUND;
  flash.open = true;
  *out = 1;
  return ESP_OK;
}

void nvs_close(nvs_handle_t) {
  assert(flash.open);
  flash.open = false;
  flash.pending.clear();
}

esp_err_t nvs_find_key(nvs_handle_t, const char *key, nvs_type_t *out) {
  assert(flash.open);
  auto entry = flash.saved.find(key);
  if (entry == flash.saved.end())
    return ESP_ERR_NVS_NOT_FOUND;
  *out = entry->second.type;
  return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t, const char *key, void *out, size_t *size) {
  assert(flash.open);
  if (flash.fail_read)
    return ESP_FAIL;
  auto &bytes = flash.saved.at(key).value;
  if (*size < bytes.size())
    return ESP_ERR_NVS_INVALID_LENGTH;
  *size = bytes.size();
  if (*size)
    std::memcpy(out, bytes.data(), *size);
  return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t, const char *key, const void *data, size_t size) {
  assert(flash.open);
  if (++flash.sets == flash.fail_set)
    return ESP_FAIL;
  const auto *bytes = static_cast<const uint8_t *>(data);
  auto &entries = flash.persist_on_set ? flash.saved : flash.pending;
  entries[key] = {NVS_TYPE_BLOB, {bytes, bytes + size}};
  return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t) {
  assert(flash.open);
  if (++flash.commits == flash.fail_commit)
    return ESP_FAIL;
  flash.saved.merge(flash.pending);
  return ESP_OK;
}

int main() {
  ControllerBinding verified{0x0123456789abULL, {}}, other{0xfedcba987654ULL, {}};
  verified.fingerprint.fill(0x5a);
  other.fingerprint.fill(0xa5);
  auto expect = [&](BindingStatus status) {
    ControllerBinding got = other;
    assert(load_controller_binding(got) == status);
    auto &expected = status == BindingStatus::VALID ? verified : other;
    assert(got.address == expected.address && got.fingerprint == expected.fingerprint);
  };
  auto expect_pin = [&](BindingStatus status) {
    auto got = other.fingerprint;
    assert(load_controller_pin(verified.address, got) == status);
    assert(got == (status == BindingStatus::VALID ? verified.fingerprint : other.fingerprint));
  };
  expect_pin(BindingStatus::MISSING);
  assert(save_controller_pin(verified.address, verified.fingerprint));
  expect_pin(BindingStatus::VALID);
  expect(BindingStatus::MISSING);
  assert(save_controller_pin(verified.address, verified.fingerprint));
  assert(!save_controller_pin(verified.address, other.fingerprint) && flash.sets == 1);
  flash.saved.begin()->second.type = NVS_TYPE_U8;
  expect_pin(BindingStatus::CORRUPT);
  assert(!save_controller_pin(verified.address, verified.fingerprint) && flash.sets == 1);
  flash.saved.begin()->second.type = NVS_TYPE_BLOB;
  flash.saved.begin()->second.value.pop_back();
  expect_pin(BindingStatus::CORRUPT);
  flash.fail_open = true;
  expect_pin(BindingStatus::ERROR);
  flash = {};
  expect(BindingStatus::MISSING);
  assert(!save_controller_binding(ControllerBinding{}) && flash.sets == 0);
  assert(save_controller_binding(verified));
  expect(BindingStatus::VALID);
  assert(flash.sets == 2 && flash.commits == 2);
  assert(save_controller_binding(verified) && flash.sets == 2);
  assert(!save_controller_binding(other) && flash.sets == 2);
  assert(!save_controller_binding({verified.address, other.fingerprint}) && flash.sets == 2);
  const auto valid = flash.saved;

  // Fixed-MAC firmware reads the original 32-byte pin under the same hex key.
  constexpr char LEGACY[] = "0123456789ab";
  constexpr char BINDING[] = "auto_binding";
  assert(valid.at(LEGACY).value == std::vector<uint8_t>(verified.fingerprint.begin(), verified.fingerprint.end()));
  flash.saved.erase(BINDING);
  expect(BindingStatus::MISSING);
  assert(!save_controller_binding({verified.address, other.fingerprint}) && flash.sets == 2);
  assert(save_controller_binding(verified) && flash.sets == 3);
  flash.fail_open = true;
  expect(BindingStatus::ERROR);
  assert(!save_controller_binding(verified));
  flash.fail_open = false;
  flash.fail_read = true;
  expect(BindingStatus::ERROR);
  assert(!save_controller_binding(verified));

  auto check_corrupt = [&]() {
    expect(BindingStatus::CORRUPT);
    assert(!save_controller_binding(verified) && flash.sets == 0);
    flash.saved = valid;
  };
  flash = {};
  flash.saved = valid;
  flash.saved[BINDING].type = NVS_TYPE_U8;
  check_corrupt();
  flash.saved[BINDING].value.pop_back();
  check_corrupt();
  flash.saved[BINDING].value.push_back(0);
  check_corrupt();
  flash.saved[BINDING].value[0] = 99;
  check_corrupt();
  std::fill_n(flash.saved[BINDING].value.begin() + 1, 6, 0);
  check_corrupt();
  flash.saved[LEGACY].value[0] ^= 1;
  check_corrupt();
  flash.saved[LEGACY].type = NVS_TYPE_U8;
  check_corrupt();

  // Simulate interrupted enrollment at either write. The API permits a write
  // to land before commit returns, so exercise buffered and write-through NVS.
  for (bool immediate : {false, true}) {
    for (bool fail_during_commit : {false, true}) {
      for (unsigned failed_write : {1U, 2U}) {
        flash = {};
        flash.persist_on_set = immediate;
        if (fail_during_commit)
          flash.fail_commit = failed_write;
        else
          flash.fail_set = failed_write;
        assert(!save_controller_binding(verified));
        const bool binding_landed = immediate && fail_during_commit && failed_write == 2;
        expect(binding_landed ? BindingStatus::VALID : BindingStatus::MISSING);
        if (flash.saved.count(LEGACY))
          assert(!save_controller_binding({verified.address, other.fingerprint}));
        assert(save_controller_binding(verified));
        expect(BindingStatus::VALID);
        assert(!save_controller_binding(other));
      }
    }
  }
  std::cout << "Controller binding storage checks passed.\n";
}
