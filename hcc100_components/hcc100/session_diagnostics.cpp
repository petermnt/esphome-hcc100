#include "session_diagnostics.h"

#include <cmath>
#include <cstdio>
#include <nvs.h>

namespace esphome::hcc100 {
namespace {
constexpr char NAMESPACE[] = "hcc100_diag_v1";
static_assert(sizeof(DisconnectRecord) == 168);
}  // namespace

bool DisconnectRecord::load(const char *key) {
  nvs_handle_t handle;
  if (nvs_open(NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
    return false;
  size_t size = sizeof(*this);
  const auto status = nvs_get_blob(handle, key, this, &size);
  nvs_close(handle);
  return status == ESP_OK && size == sizeof(*this) && reason[0] != 0 && reason[sizeof(reason) - 1] == 0 &&
         request[0] != 0 && request[sizeof(request) - 1] == 0;
}

bool DisconnectRecord::save(const char *key) const {
  nvs_handle_t handle;
  if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    return false;
  const bool saved = nvs_set_blob(handle, key, this, sizeof(*this)) == ESP_OK && nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  return saved;
}

float connected_rssi_dbm(bool success, int8_t rssi) {
  // The controller uses 127 for an unavailable reading.
  return success && rssi >= -127 && rssi <= 20 ? static_cast<float>(rssi) : NAN;
}

float supervision_timeout_ms(uint16_t units) {
  return units >= 10 && units <= 3200 ? static_cast<float>(units * 10U) : NAN;
}

std::string ble_disconnect_reason(uint16_t code) {
  const char *detail;
  switch (code) {
    case 0x08: detail = "link timeout"; break;
    case 0x13: detail = "controller ended connection"; break;
    case 0x14: detail = "controller low on resources"; break;
    case 0x15: detail = "controller powering off"; break;
    case 0x16: detail = "local host ended connection"; break;
    case 0x22: detail = "link-layer response timeout"; break;
    default: detail = "connection closed"; break;
  }
  char reason[80];
  std::snprintf(reason, sizeof(reason), "BLE 0x%02X - %s", static_cast<unsigned>(code), detail);
  return reason;
}

void SessionDiagnostics::write_failed(uint64_t now_ms, uint16_t status) {
  if (active() && !failed_write_)
    failed_write_ = WriteFailure{now_ms, static_cast<uint32_t>(now_ms) - write_started_ms_, status, saw_rx_};
}

bool SessionDiagnostics::finish(uint64_t now_ms, const char *reason, const std::string &request,
                                DisconnectRecord &record) {
  if (!active())
    return false;
  if (failed_write_) {
    const auto &failure = *failed_write_;
    now_ms = failure.at_ms;  // Exclude the time spent waiting for BLE teardown.
    std::snprintf(record.reason, sizeof(record.reason), "GATT write 0x%02X (%ums, RX=%d), ESP closing | %s",
                  static_cast<unsigned>(failure.status), static_cast<unsigned>(failure.elapsed_ms),
                  static_cast<int>(failure.saw_rx), reason);
  } else {
    std::snprintf(record.reason, sizeof(record.reason), "%s", reason);
  }
  record.duration_s = static_cast<uint32_t>((now_ms - *started_ms_) / 1000);
  record.polls = polls_;
  std::snprintf(record.request, sizeof(record.request), "%s", request.empty() ? "None (between polls)" : request.c_str());
  started_ms_.reset();
  return true;
}

}  // namespace esphome::hcc100
