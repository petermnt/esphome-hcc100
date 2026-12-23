#include "../hcc100_components/hcc100/binding_store.h"
#include "../hcc100_components/hcc100/session_diagnostics.h"
#include <nvs.h>

#include <algorithm>
#include <cassert>
#include <cmath>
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
  const char *expected_namespace{"hcc100"};
  std::map<std::string, Entry> saved, pending;
  unsigned sets{}, commits{}, fail_set{}, fail_commit{};
  bool fail_open{}, fail_read{}, persist_on_set{}, open{};
} flash;

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out) {
  assert(!flash.open && std::strcmp(name, flash.expected_namespace) == 0);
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
  if (!flash.saved.count(key))
    return ESP_ERR_NVS_NOT_FOUND;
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
  for (const auto &[key, entry] : flash.pending)
    flash.saved[key] = entry;
  return ESP_OK;
}

static void test_write_failure_diagnostics() {
  flash = {};
  flash.expected_namespace = "hcc100_diag_v1";
  constexpr char KEY[] = "0123456789ab";
  const std::string request = "Zone 3 demand and open outputs (229, 238)";
  SessionDiagnostics session;
  DisconnectRecord record;
  // A failed pairing must not replace the last authenticated session.
  session.write_failed(1, 0x85);
  assert(!session.finish(2, "BLE cleanup", "", record));

  // Link drops during a write. Bluedroid completes the write first. Timer
  // wraps, then cleanup takes several seconds and generates a second event.
  constexpr uint64_t start = 0xFFFFF000ULL;
  session.begin(start);
  session.poll_completed();
  session.write_started(static_cast<uint32_t>(start + 2000));
  session.write_notification();
  session.write_started(static_cast<uint32_t>(start + 4000));
  session.write_failed(start + 4200, 0x85);
  session.write_failed(start + 4250, 0x03);
  assert(session.finish(start + 8300, ble_disconnect_reason(0x08).c_str(), request, record));
  assert(!session.finish(start + 8400, ble_disconnect_reason(0x16).c_str(), "", record));
  assert(record.duration_s == 4 && record.polls == 1 && record.request == request);
  assert(std::string(record.reason) == "GATT write 0x85 (200ms, RX=0), ESP closing | BLE 0x08 - link timeout");
  DisconnectRecord restored;
  assert(record.save(KEY) && flash.sets == 1 && restored.load(KEY));
  assert(std::strcmp(record.reason, restored.reason) == 0 && restored.request == request);

  // A notification may arrive ahead of a failed acknowledgement. Report the
  // local close as cleanup without replacing the write error.
  session.begin(1000);
  session.write_started(1100);
  session.write_notification();
  session.write_failed(1120, 0x03);
  assert(session.finish(1140, ble_disconnect_reason(0x16).c_str(), request, record));
  assert(std::string(record.reason) ==
         "GATT write 0x03 (20ms, RX=1), ESP closing | BLE 0x16 - local host ended connection");

  // No raw event arrived. Even the longest numeric fields must fit the old record.
  session.begin(0);
  session.write_started(0);
  session.write_failed(UINT32_MAX, 0xFFFF);
  assert(session.finish(1ULL << 32, "BLE session ended without a reason code", request, record));
  assert(std::string(record.reason) ==
         "GATT write 0xFFFF (4294967295ms, RX=0), ESP closing | BLE session ended without a reason code");
  session.begin(5000);
  assert(session.finish(7000, ble_disconnect_reason(0x13).c_str(), "", record));
  assert(ble_disconnect_reason(0x13) == record.reason && record.duration_s == 2 && record.polls == 0);
  flash = {};
}

static void test_diagnostics() {
  constexpr char KEY[] = "0123456789ab";
  flash = {};
  flash.expected_namespace = "hcc100_diag_v1";
  DisconnectRecord record;
  SessionDiagnostics session;
  assert(!record.load(KEY));
  assert(!session.finish(100, "Handshake failed", "", record));
  // Cross the 32-bit millisecond wrap during a multi-day session.
  constexpr uint64_t start = 0xFFFFFF00ULL;
  session.begin(start);
  assert(session.active() && session.poll_completed() == 1 && session.poll_completed() == 2);
  assert(flash.sets == 0);
  const std::string request = "Zone 1 demand and open outputs (229, 238)";
  assert(session.finish(start + 206520999, "Controller read timed out", request, record));
  assert(!session.active());
  assert(!session.finish(start + 206521000, "BLE cleanup", "", record));
  assert(record.duration_s == 206520 && record.polls == 2);
  assert(std::string(record.reason) == "Controller read timed out" && record.request == request);
  assert(record.save(KEY) && flash.sets == 1 && flash.commits == 1);
  DisconnectRecord restored;
  assert(!restored.load("fedcba987654"));
  assert(restored.load(KEY) && restored.duration_s == record.duration_s && restored.polls == record.polls);
  assert(std::strcmp(restored.reason, record.reason) == 0 && restored.request == request);

  assert(ble_disconnect_reason(0x08) == "BLE 0x08 - link timeout");
  assert(ble_disconnect_reason(0x13) == "BLE 0x13 - controller ended connection");
  assert(ble_disconnect_reason(0x16) == "BLE 0x16 - local host ended connection");
  assert(ble_disconnect_reason(0x100) == "BLE 0x100 - connection closed");
  session.begin(1000);
  assert(session.poll_completed() == 1);
  assert(session.finish(5000, ble_disconnect_reason(0x13).c_str(), "", record));
  assert(record.duration_s == 4 && record.polls == 1 && std::string(record.request) == "None (between polls)");
  flash.fail_set = flash.sets + 1;
  assert(!record.save(KEY) && !flash.open);
  assert(restored.load(KEY) && restored.polls == 2);
  assert(record.save(KEY) && restored.load(KEY) && restored.polls == 1);
  assert(ble_disconnect_reason(0x13) == restored.reason);
  flash.saved.at(KEY).value.back() = 1;
  assert(!restored.load(KEY));
  flash.saved.at(KEY).value.pop_back();
  assert(!restored.load(KEY));
  flash = {};
}

static void test_link_measurements() {
  assert(connected_rssi_dbm(true, -78) == -78);
  assert(connected_rssi_dbm(true, -127) == -127);
  assert(connected_rssi_dbm(true, 20) == 20);
  assert(std::isnan(connected_rssi_dbm(true, 127)));
  assert(std::isnan(connected_rssi_dbm(true, -128)));
  assert(std::isnan(connected_rssi_dbm(true, 21)));
  assert(std::isnan(connected_rssi_dbm(false, -55)));
  assert(supervision_timeout_ms(10) == 100);
  assert(supervision_timeout_ms(400) == 4000);
  assert(supervision_timeout_ms(3200) == 32000);
  assert(std::isnan(supervision_timeout_ms(9)));
  assert(std::isnan(supervision_timeout_ms(3201)));
}

int main() {
  test_link_measurements();
  test_write_failure_diagnostics();
  test_diagnostics();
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
  std::cout << "Controller binding and session diagnostics checks passed.\n";
}
