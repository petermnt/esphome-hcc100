#include "hcc100.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <esp_gap_ble_api.h>
#include <nvs.h>
#include "binding_store.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#if defined(USE_HCC100_AUTO_NAMES) && defined(USE_API)
#include "esphome/components/api/api_connection.h"
#include "esphome/components/api/api_server.h"
#endif

namespace esphome::hcc100 {
using esp32_ble_tracker::ClientState;
static const char *const TAG = "hcc100";
static constexpr uint32_t ATTEMPT_MS = 50000;
static constexpr uint32_t RETRY_MS = 3000;
static constexpr uint32_t CANCEL_TIMEOUT_MS = 10000;
static constexpr uint32_t READ_TIMEOUT_MS = 20000;
#ifdef USE_HCC100_AUTO_NAMES
static constexpr uint32_t NAME_REFRESH_MS = 300000;
static constexpr const char *NAMES_NAMESPACE = "hcc100_names";
#endif

// ESP32 starts at the Unix epoch before a network/RTC source sets the clock.
// Certificate validity is separately checked against actual UTC in AuthCrypto.
static bool clock_set() { return std::time(nullptr) >= 1577836800; }

void Hcc100::setup() {
  BLEClientBase::setup();
  this->set_auto_connect(true);
  this->pin_store_ok_ = this->restore_target_();
  if (this->diagnostics_.esp32_uptime != nullptr) {
    this->publish_uptime_();
    this->set_interval("uptime", 60000, [this]() { this->publish_uptime_(); });
    DisconnectRecord record;
    if (this->get_address() != 0 && record.load(this->nvs_key_))
      this->publish_disconnect_(record);
    else
      this->diagnostics_.successful_polls->publish_state(0);
  }
#ifdef USE_HCC100_AUTO_NAMES
  if (this->pin_store_ok_ && this->get_address() != 0)
    this->restore_zone_names_();
#endif
  this->idle_status_();
  this->set_interval("clock", 1000, [this]() {
    this->idle_status_();
    // The tracker can still be STARTING when authentication finishes.
    this->pause_scan_if_authenticated_();
  });
}

void Hcc100::set_target_(uint64_t address) {
  this->set_address(address);
  std::snprintf(this->nvs_key_, sizeof(this->nvs_key_), "%012llx", static_cast<unsigned long long>(address));
}

bool Hcc100::restore_target_() {
  if (this->get_address() != 0) {
    this->set_target_(this->get_address());
    return this->load_pin_();
  }
  ControllerBinding binding;
  const auto status = load_controller_binding(binding);
  if (status == BindingStatus::MISSING)
    return true;
  if (status != BindingStatus::VALID) {
    ESP_LOGE(TAG, "Could not read the saved controller binding");
    return false;
  }
  if (this->explicit_pin_ && this->pin_ != binding.fingerprint) {
    ESP_LOGE(TAG, "Configured fingerprint conflicts with the saved controller binding");
    return false;
  }
  this->set_target_(binding.address);
  this->pin_ = binding.fingerprint;
  this->pinned_ = true;
  return true;
}

bool Hcc100::select_candidate_(uint64_t address) {
  this->provisional_ = true;
  this->set_target_(address);
  if (this->load_pin_())
    return true;
  ESP_LOGW(TAG, "Could not verify the stored certificate pin for the discovered address");
  this->release_candidate_();
  return false;
}

void Hcc100::release_candidate_() {
  if (!this->provisional_)
    return;
  this->provisional_ = false;
  this->set_address(0);
  this->nvs_key_[0] = '\0';
  this->pinned_ = this->explicit_pin_;
  if (!this->explicit_pin_)
    this->pin_.fill(0);
}

#ifdef USE_HCC100_AUTO_NAMES
bool Hcc100::restore_zone_names_() {
  nvs_handle_t handle;
  auto err = nvs_open(NAMES_NAMESPACE, NVS_READONLY, &handle);
  if (err == ESP_OK) {
    std::array<uint8_t, ZoneNames::MAX_BLOB_SIZE> data;
    size_t size = data.size();
    err = nvs_get_blob(handle, this->nvs_key_, data.data(), &size);
    nvs_close(handle);
    if (err == ESP_OK && this->names_.decode(data.data(), size))
      return this->apply_zone_names_();
  }
  if (err != ESP_ERR_NVS_NOT_FOUND)
    ESP_LOGW(TAG, "Could not restore room names; waiting for controller discovery");
  return false;
}

bool Hcc100::save_zone_names_() {
  nvs_handle_t handle;
  if (nvs_open(NAMES_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    return false;
  const auto data = this->names_.encode();
  auto err = nvs_set_blob(handle, this->nvs_key_, data.data(), data.size());
  if (err == ESP_OK)
    err = nvs_commit(handle);
  nvs_close(handle);
  return err == ESP_OK;
}

void Hcc100::update_zone_names_(const PollSnapshot &snapshot) {
  const auto &reported = this->auth_.controller_zone_names();
  const bool rejected = this->reading_names_ && this->auth_.zone_names_rejected();
  const bool retry_before_fallback = rejected && !this->last_name_read_rejected_;
  if (this->reading_names_)
    this->last_name_read_rejected_ = rejected;
  bool changed = false;
  for (size_t i = 0; i < snapshot.zones.size(); ++i) {
    const bool assigned = snapshot.zones[i].assigned_mask != 0;
    if (assigned && ((!this->names_.assigned(i) && !this->reading_names_) ||
                     (!this->names_.known(i) && retry_before_fallback))) {
      // Fetch a newly assigned room's current label. Retry one rejected name
      // request before exposing an unknown room under a numbered fallback.
      this->refresh_names_next_ = true;
      continue;
    }
    std::string_view label;
    if (this->reading_names_ && reported[i])
      label = *reported[i];
    changed |= this->names_.update(i, assigned, label);
  }
  if (changed || (this->reading_names_ && this->names_dirty_)) {
    this->names_dirty_ = !this->save_zone_names_();
    if (this->names_dirty_)
      ESP_LOGW(TAG, "Could not save room names; will retry");
  }
  const bool inventory_changed = changed && this->apply_zone_names_();
  if (!inventory_changed && !this->restored_inventory_)
    return;
  this->restored_inventory_ = false;
  ESP_LOGI(TAG, "Room inventory updated");
#ifdef USE_API
  // HA fetches DeviceInfo and the entity list on each API connection. Refresh
  // that inventory once for the whole poll; the HCC100 BLE client stays up.
  for (const auto &client : api::global_api_server->active_clients()) {
    if (client->is_authenticated() && !client->is_marked_for_removal() &&
        std::string_view(client->get_name()).starts_with("Home Assistant ")) {
      if (!client->send_message(api::DisconnectRequest{}))
        client->on_fatal_error();
    }
  }
#endif
}
#endif

bool Hcc100::load_pin_() {
  this->pinned_ = this->explicit_pin_;
  if (this->explicit_pin_ && !this->provisional_)
    return true;
  std::array<uint8_t, 32> stored{};
  const auto status = load_controller_pin(this->get_address(), stored);
  if (status == BindingStatus::MISSING)
    return true;
  if (status != BindingStatus::VALID || (this->explicit_pin_ && stored != this->pin_))
    return false;
  this->pin_ = stored;
  this->pinned_ = true;
  return true;
}

bool Hcc100::save_authenticated_target_() {
  if (this->pinned_ && !this->provisional_)
    return true;
  ControllerBinding verified{this->get_address(), {}};
  std::copy_n(this->auth_.fingerprint(), verified.fingerprint.size(), verified.fingerprint.begin());
  if (this->provisional_) {
    if (!save_controller_binding(verified))
      return false;
    this->provisional_ = false;
#ifdef USE_HCC100_AUTO_NAMES
    // A former fixed-MAC install may already have a room cache for this
    // controller. Announce restored rooms together with the first live poll.
    this->restored_inventory_ = this->restore_zone_names_();
#endif
    ESP_LOGI(TAG, "Saved authenticated HCC100 address %s", this->address_str());
  } else if (!save_controller_pin(verified.address, verified.fingerprint)) {
    return false;
  }
  this->pin_ = verified.fingerprint;
  this->pinned_ = true;
  return true;
}

void Hcc100::status_(const char *text) {
  if (this->last_status_ != nullptr && std::strcmp(text, this->last_status_) == 0)
    return;
  this->last_status_ = text;  // All labels have static lifetime.
  ESP_LOGI(TAG, "%s", text);
  if (this->status_sensor_ != nullptr)
    this->status_sensor_->publish_state(text);
}

void Hcc100::pause_scan_if_authenticated_() {
  if (!this->pause_scan_enabled_ || (this->phase_ != Phase::READY && this->phase_ != Phase::POLL))
    return;
  auto *tracker = esp32_ble_tracker::global_esp32_ble_tracker;
  if (tracker == nullptr || !tracker->scan_running())
    return;
  // stop_scan() also clears continuous scanning. Only restore it if we
  // stopped a running scanner and the node was configured to keep scanning.
  this->resume_scan_ = this->continuous_scan_;
  tracker->stop_scan();
  ESP_LOGI(TAG, "Pausing BLE scanning while authenticated");
}

void Hcc100::idle_status_() {
  if (this->phase_ != Phase::WAIT || this->cooldown_)
    return;
  this->discovery_.expire(millis());
  if (!this->pin_store_ok_)
    this->status_("Certificate storage unavailable");
  else if (!clock_set())
    this->status_("Waiting for clock");
  else if (this->discovery_.state() == ControllerDiscovery::State::MULTIPLE)
    this->status_("Multiple controllers found - set hcc100_mac or retry with one");
  else if (this->discovery_.state() == ControllerDiscovery::State::LISTENING)
    this->status_("Checking for other controllers");
  else
    this->status_("Waiting for controller button");
}

bool Hcc100::parse_device(const esp32_ble_tracker::ESPBTDevice &device) {
  if (this->phase_ != Phase::WAIT || this->cooldown_ || !this->pin_store_ok_ || !clock_set())
    return false;
  if (this->get_address() != 0) {
    if (!BLEClientBase::parse_device(device))
      return false;
    this->start_pairing_window_();
    return true;
  }

  if (this->state() != ClientState::IDLE || this->get_gattc_if() == ESP_GATT_IF_NONE)
    return false;
  const auto &services = device.get_service_uuids();
  const auto service = esp32_ble_tracker::ESPBTUUID::from_uint16(0xf300);
  const auto name = device.get_name();
  if (!matches_hcc100_advertisement({name.c_str(), name.size()},
                                    std::find(services.begin(), services.end(), service) != services.end()))
    return false;
  const auto previous = this->discovery_.state();
  const bool first = this->discovery_.observe({device.address_uint64(), static_cast<uint8_t>(device.get_address_type())},
                                               millis());
  if (first || previous != this->discovery_.state()) {
    char address[MAC_ADDRESS_PRETTY_BUFFER_SIZE];
    ESP_LOGI(TAG, "Discovered HCC100 candidate %s", device.address_str_to(address));
    this->idle_status_();
  }
  if (first)
    this->set_timeout("find_controller", ControllerDiscovery::LISTEN_MS, [this]() { this->finish_discovery_(); });
  return true;
}

void Hcc100::finish_discovery_() {
  const auto candidate = this->discovery_.take(millis());
  if (candidate.address == 0 || this->phase_ != Phase::WAIT || this->cooldown_ || !this->pin_store_ok_ ||
      !clock_set() || this->get_address() != 0 || this->state() != ClientState::IDLE ||
      this->get_gattc_if() == ESP_GATT_IF_NONE)
    return;
  if (!this->select_candidate_(candidate.address))
    return;
  // The advertiser may already have stopped. Use the address type from the
  // original report and let the tracker stop the scan and promote this client.
  this->set_remote_addr_type(static_cast<esp_ble_addr_type_t>(candidate.address_type));
  this->start_pairing_window_();
  this->set_state(ClientState::DISCOVERED);
}

void Hcc100::start_pairing_window_() {
  this->phase_ = Phase::OPEN;
  this->status_("Controller found - confirm on controller");
  this->set_timeout("handshake", ATTEMPT_MS, [this]() { this->fail_("Connection or handshake timed out"); });
}

void Hcc100::publish_uptime_() {
  this->diagnostics_.esp32_uptime->publish_state(millis_64() / 1000ULL);
}

void Hcc100::sample_link_() {
  // Read the negotiated values from the stack. The tracker does not forward
  // connection parameter updates to clients. Neither query sends a GATT write.
  esp_gap_conn_params_t params{};
  const bool valid = esp_ble_get_current_conn_params(this->get_remote_bda(), &params) == ESP_OK;
  this->diagnostics_.supervision_timeout->publish_state(valid ? supervision_timeout_ms(params.timeout) : NAN);

  if (this->rssi_pending_)
    return;
  if (esp_ble_gap_read_rssi(this->get_remote_bda()) != ESP_OK) {
    this->diagnostics_.connected_rssi->publish_state(NAN);
    return;
  }
  this->rssi_pending_ = true;
  // A missing GAP callback must not block subsequent samples or end the session.
  this->set_timeout("link_rssi", 5000, [this]() {
    this->rssi_pending_ = false;
    this->diagnostics_.connected_rssi->publish_state(NAN);
  });
}

void Hcc100::gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  BLEClientBase::gap_event_handler(event, param);
  if (event != ESP_GAP_BLE_READ_RSSI_COMPLETE_EVT || !this->rssi_pending_ ||
      !this->check_addr(param->read_rssi_cmpl.remote_addr))
    return;
  this->cancel_timeout("link_rssi");
  this->rssi_pending_ = false;
  const auto &result = param->read_rssi_cmpl;
  this->diagnostics_.connected_rssi->publish_state(
      connected_rssi_dbm(result.status == ESP_BT_STATUS_SUCCESS, result.rssi));
}

void Hcc100::publish_disconnect_(const DisconnectRecord &record) {
  const auto &sensors = this->diagnostics_;
  sensors.last_disconnect_reason->publish_state(record.reason);
  sensors.last_failed_request->publish_state(record.request);
  sensors.last_session_duration->publish_state(record.duration_s);
  sensors.successful_polls->publish_state(record.polls);
}

void Hcc100::record_disconnect_(const char *reason) {
  if (!this->session_.active())
    return;
  DisconnectRecord record;
  if (!this->session_.finish(millis_64(), reason, this->auth_.current_request(this->write_pending_), record))
    return;
  ESP_LOGW(TAG, "Session ended after %u s and %u polls: %s, request: %s",
           static_cast<unsigned>(record.duration_s), static_cast<unsigned>(record.polls), record.reason, record.request);
  this->publish_disconnect_(record);
  // Only persist at session end. Never write flash on the 15-second polling path.
  if (!record.save(this->nvs_key_))
    ESP_LOGW(TAG, "Could not persist disconnect diagnostics");
}

void Hcc100::end_attempt_() {
  this->record_disconnect_("BLE session ended without a reason code");
  this->stop_polling_();
  this->cancel_timeout("handshake");
  this->cancel_timeout("open_retry");
  this->cancel_timeout("cancel_open");
  this->auth_.reset();
  this->reader_ = FrameReader(this->input_.data(), this->input_.size());
  this->writer_ = FrameWriter();
  this->outbound_.clear();
  this->write_pending_ = false;
  this->tx_ = this->rx_ = this->cccd_ = 0;
  this->mtu_ = 23;
  this->release_candidate_();
  this->phase_ = Phase::WAIT;
  this->cooldown_ = true;
  this->status_("Disconnected - waiting to retry");
  this->set_timeout("retry", RETRY_MS, [this]() {
    if (this->resume_scan_) {
      this->resume_scan_ = false;
      auto *tracker = esp32_ble_tracker::global_esp32_ble_tracker;
      tracker->set_scan_continuous(true);
      tracker->start_scan_if_idle();
      ESP_LOGI(TAG, "Resuming BLE scanning for controller discovery");
    }
    this->cooldown_ = false;
    this->idle_status_();
  });
}

void Hcc100::fail_(const char *reason) {
  this->record_disconnect_(reason);
  ESP_LOGW(TAG, "%s", reason);
  this->begin_teardown_();
}

void Hcc100::begin_teardown_() {
  this->stop_polling_();
  this->phase_ = Phase::TEARDOWN;
  this->cancel_timeout("handshake");
  this->cancel_timeout("open_retry");
  this->status_("Disconnecting");
  if (this->state() == ClientState::IDLE || this->state() == ClientState::DISCOVERED) {
    // Parked for retry or tracker promotion. No GATT open is outstanding.
    this->set_idle_();
    return;
  }
  if (this->state() == ClientState::CONNECTING) {
    this->disconnect();  // If OPEN races the cancel, the base client closes the link.
    if (this->conn_id_ == esp32_ble_client::UNSET_CONN_ID) {
      esp_ble_gattc_cancel_open_params_t cancel{};
      cancel.gattc_if = this->get_gattc_if();
      std::memcpy(cancel.remote_bda, this->get_remote_bda(), sizeof(cancel.remote_bda));
      if (esp_ble_gattc_cancel_open(&cancel) != ESP_OK)
        ESP_LOGD(TAG, "Open cancellation pending controller response");
    }
    this->set_timeout("cancel_open", CANCEL_TIMEOUT_MS, [this]() {
      if (this->phase_ == Phase::TEARDOWN && this->state() == ClientState::CONNECTING) {
        if (this->conn_id_ != esp32_ble_client::UNSET_CONN_ID)
          this->unconditional_disconnect();
        else
          this->set_idle_();  // Neither OPEN nor CANCEL_OPEN arrived.
      }
    });
    return;
  }
  this->disconnect();
}

void Hcc100::set_state(ClientState state) {
  BLEClientBase::set_state(state);
  if (state == ClientState::INIT) {
    this->cancel_timeout("find_controller");
    this->discovery_ = {};
  }
  if (this->phase_ == Phase::WAIT)
    return;
  if (this->phase_ == Phase::OPEN && state == ClientState::IDLE) {
    // The HCC100 may refuse an open before the user confirms. The first
    // advertisement supplied the address type and started the fixed deadline.
    this->set_timeout("open_retry", RETRY_MS, [this]() {
      if (this->phase_ == Phase::OPEN && this->state() == ClientState::IDLE &&
          this->get_gattc_if() != ESP_GATT_IF_NONE)
        this->set_state(ClientState::DISCOVERED);
    });
  } else if (state == ClientState::DISCONNECTING && this->phase_ != Phase::OPEN) {
    // If the physical link dropped before GATT OPEN, keep the window and
    // retry only after CLOSE has released the stack's resources.
    this->stop_polling_();
    this->phase_ = Phase::TEARDOWN;
    this->cancel_timeout("handshake");
    this->cancel_timeout("open_retry");
    this->status_("Disconnecting");
  } else if (state == ClientState::IDLE || state == ClientState::INIT) {
    this->end_attempt_();
  }
}

void Hcc100::subscribe_() {
  auto *tx = this->get_characteristic(0xf300, 0xb835);
  auto *rx = this->get_characteristic(0xf300, 0xb836);
  if (tx == nullptr || rx == nullptr || !(tx->properties & ESP_GATT_CHAR_PROP_BIT_WRITE) ||
      !(rx->properties & (ESP_GATT_CHAR_PROP_BIT_NOTIFY | ESP_GATT_CHAR_PROP_BIT_INDICATE))) {
    this->fail_("Missing HCC100 GATT characteristics or required properties");
    return;
  }
  auto *cccd = rx->get_descriptor(0x2902);
  if (cccd == nullptr) {
    this->fail_("Missing notification descriptor");
    return;
  }
  this->tx_ = tx->handle;
  this->rx_ = rx->handle;
  this->cccd_ = cccd->handle;
  this->phase_ = Phase::SUBSCRIBE;
  if (this->register_for_notify(this->rx_) != ESP_OK)
    this->fail_("Could not register for HCC100 notifications");
}

void Hcc100::stop_polling_() {
  this->cancel_timeout("next_poll");
  this->cancel_timeout("read_deadline");
  this->cancel_timeout("link_rssi");
  this->rssi_pending_ = false;
  if (this->phase_ == Phase::READY || this->phase_ == Phase::POLL) {
    if (this->diagnostics_.connected_rssi != nullptr) {
      this->diagnostics_.connected_rssi->publish_state(NAN);
      this->diagnostics_.supervision_timeout->publish_state(NAN);
    }
    this->invalidate();
  }
}

void Hcc100::start_poll_() {
  if (this->phase_ != Phase::READY)
    return;
  bool refresh_names = false;
#ifdef USE_HCC100_AUTO_NAMES
  this->reading_names_ = this->refresh_names_next_ || millis() - this->names_checked_ms_ >= NAME_REFRESH_MS;
  if (this->reading_names_) {
    this->names_checked_ms_ = millis();
    this->refresh_names_next_ = false;
    refresh_names = true;
  }
#endif
  if (!this->auth_.start_poll(refresh_names)) {
    this->fail_(this->auth_.error());
    return;
  }
  this->phase_ = Phase::POLL;
  this->poll_started_ms_ = millis();
  this->pump_();
}

void Hcc100::finish_exchange_() {
  if (this->phase_ == Phase::AUTH && this->auth_.ready()) {
    if (!this->save_authenticated_target_()) {
      this->fail_("Could not save the authenticated controller identity");
      return;
    }
    this->cancel_timeout("handshake");
    this->phase_ = Phase::READY;
    if (this->diagnostics_.successful_polls != nullptr) {
      this->session_.begin(millis_64());
      this->diagnostics_.successful_polls->publish_state(0);
    }
    this->pause_scan_if_authenticated_();
    this->status_("Authenticated");
    this->publish_firmware(this->auth_.firmware());
#ifdef USE_HCC100_AUTO_NAMES
    this->refresh_names_next_ = true;
    this->last_name_read_rejected_ = false;
#endif
    this->start_poll_();
  } else if (this->phase_ == Phase::POLL && this->auth_.poll_result() != nullptr) {
    this->cancel_timeout("read_deadline");
#ifdef USE_HCC100_AUTO_NAMES
    this->update_zone_names_(*this->auth_.poll_result());
#endif
    this->publish(*this->auth_.poll_result());
    if (this->session_.active()) {
      this->diagnostics_.successful_polls->publish_state(this->session_.poll_completed());
      this->sample_link_();
    }
    this->phase_ = Phase::READY;
    const uint32_t elapsed = millis() - this->poll_started_ms_;
    ESP_LOGD(TAG, "Controller poll completed in %u ms", static_cast<unsigned>(elapsed));
    const uint32_t delay = elapsed < this->poll_interval_ms_ ? this->poll_interval_ms_ - elapsed : this->poll_interval_ms_;
    this->set_timeout("next_poll", delay, [this]() { this->start_poll_(); });
  }
}

void Hcc100::pump_() {
  if ((this->phase_ != Phase::AUTH && this->phase_ != Phase::POLL) || this->write_pending_)
    return;
  // A controller notification can precede the write acknowledgement. Keep the
  // outbound buffer alive and dequeue the next message only after that ack.
  if (!this->writer_.next(this->frame_)) {
    MessageType type;
    if (!this->auth_.take_output(type, this->outbound_)) {
      this->finish_exchange_();
      return;
    }
    // Each read has one deadline covering all writes, fragments and replies.
    // A timeout loses the shared cipher position, so it ends the BLE session.
    if (this->phase_ == Phase::POLL)
      this->set_timeout("read_deadline", READ_TIMEOUT_MS, [this]() { this->fail_("Controller read timed out"); });
    const size_t limit = std::clamp<int>(this->mtu_ - 7, 4, 178);
    if (!this->writer_.begin(type, this->outbound_.data(), this->outbound_.size(), limit) ||
        !this->writer_.next(this->frame_)) {
      this->fail_("Could not frame the outbound request");
      return;
    }
  }
  this->write_pending_ = true;
  this->session_.write_started(millis());
  if (esp_ble_gattc_write_char(this->get_gattc_if(), this->get_conn_id(), this->tx_, this->frame_.size,
                               this->frame_.data.data(), ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NONE) != ESP_OK)
    this->fail_("Could not submit the GATT write");
}

bool Hcc100::gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                                 esp_ble_gattc_cb_param_t *param) {
  // A late service discovery completion can otherwise move a closing client
  // back to ESTABLISHED and disarm the base client's close timeout.
  if ((event == ESP_GATTC_SEARCH_RES_EVT || event == ESP_GATTC_SEARCH_CMPL_EVT) && this->phase_ != Phase::DISCOVER)
    return false;
  if (event == ESP_GATTC_CLOSE_EVT && !this->check_addr(param->close.remote_bda))
    return false;  // A released candidate's connection id can subsequently be reused.
  // The base handler may invalidate the session or synthesize a timeout
  // during cleanup. Preserve the first matching event from the BLE stack.
  if (this->session_.active() && this->conn_id_ != esp32_ble_client::UNSET_CONN_ID &&
      (gattc_if == ESP_GATT_IF_NONE || gattc_if == this->get_gattc_if())) {
    if (event == ESP_GATTC_DISCONNECT_EVT && param->disconnect.conn_id == this->conn_id_ &&
        this->check_addr(param->disconnect.remote_bda))
      this->record_disconnect_(ble_disconnect_reason(param->disconnect.reason).c_str());
    else if (event == ESP_GATTC_CLOSE_EVT && param->close.conn_id == this->conn_id_)
      this->record_disconnect_(ble_disconnect_reason(param->close.reason).c_str());
  }
  if (event == ESP_GATTC_OPEN_EVT && gattc_if != ESP_GATT_IF_NONE && gattc_if == this->get_gattc_if() &&
      !this->check_addr(param->open.remote_bda)) {
    // A timed-out candidate may already have been released or replaced. Its
    // late OPEN still belongs to this GATT app, but not to the current attempt.
    if ((param->open.status == ESP_GATT_OK || param->open.status == ESP_GATT_ALREADY_OPEN) &&
        param->open.conn_id != this->conn_id_ && esp_ble_gattc_close(gattc_if, param->open.conn_id) != ESP_OK)
      ESP_LOGW(TAG, "Could not submit close for a released controller");
    return true;
  }
  if (event == ESP_GATTC_OPEN_EVT && this->state() != ClientState::CONNECTING) {
    if (gattc_if != this->get_gattc_if() || !this->check_addr(param->open.remote_bda))
      return false;
    if ((this->state() != ClientState::IDLE && this->state() != ClientState::DISCOVERED) ||
        (param->open.status != ESP_GATT_OK && param->open.status != ESP_GATT_ALREADY_OPEN))
      return true;
    if (this->phase_ == Phase::OPEN) {
      // Some stack-level open submission errors are followed by a successful
      // OPEN callback. Our pairing window is still active, so accept it.
      this->cancel_timeout("open_retry");
      this->set_state(ClientState::CONNECTING);
    } else {
      // A successful open can also arrive after cancellation timed out.
      this->conn_id_ = param->open.conn_id;
      this->set_disconnecting_();
      if (esp_ble_gattc_close(gattc_if, param->open.conn_id) != ESP_OK)
        ESP_LOGW(TAG, "Could not submit close for late GATT open");
      return true;
    }
  }
  if (!BLEClientBase::gattc_event_handler(event, gattc_if, param))
    return false;
  switch (event) {
    case ESP_GATTC_CANCEL_OPEN_EVT:
      if (this->phase_ == Phase::TEARDOWN && this->state() == ClientState::CONNECTING &&
          this->check_addr(param->cancel_open.remote_bda) && param->cancel_open.status == ESP_GATT_OK) {
        if (this->conn_id_ != esp32_ble_client::UNSET_CONN_ID)
          this->unconditional_disconnect();
        else
          this->set_idle_();
      }
      break;
    case ESP_GATTC_OPEN_EVT:
      if (this->phase_ == Phase::OPEN && this->state() == ClientState::CONNECTED)
        this->phase_ = Phase::DISCOVER;
      break;
    case ESP_GATTC_SEARCH_CMPL_EVT:
      if (this->phase_ == Phase::DISCOVER) {
        if (param->search_cmpl.status == ESP_GATT_OK)
          this->subscribe_();
        else
          this->fail_("GATT service discovery failed");
      }
      break;
    case ESP_GATTC_REG_FOR_NOTIFY_EVT:
      if (this->phase_ == Phase::SUBSCRIBE && param->reg_for_notify.handle == this->rx_ &&
          param->reg_for_notify.status != ESP_GATT_OK)
        this->fail_("Notification registration failed");
      break;
    case ESP_GATTC_WRITE_DESCR_EVT:
      if (this->phase_ == Phase::SUBSCRIBE && param->write.handle == this->cccd_) {
        if (param->write.status != ESP_GATT_OK) {
          this->fail_("Controller rejected notification subscription");
          break;
        }
        // BLEClientBase enables the CCCD. Its write response is the first
        // point at which replies to the client hello can be received reliably.
        this->release_services();
        this->phase_ = Phase::AUTH;
        this->status_("Authenticating");
        if (this->auth_.begin(this->pinned_ ? this->pin_.data() : nullptr, std::time(nullptr)))
          this->pump_();
        else
          this->fail_(this->auth_.error());
      }
      break;
    case ESP_GATTC_WRITE_CHAR_EVT:
      if (this->write_pending_ && param->write.handle == this->tx_ &&
          (this->phase_ == Phase::AUTH || this->phase_ == Phase::POLL)) {
        if (param->write.status == ESP_GATT_OK) {
          this->write_pending_ = false;
          this->pump_();
        } else {
          // Keep the failed write pending until a matching DISCONNECT/CLOSE
          // supplies a reason, or end_attempt_ records the no-event fallback.
          this->session_.write_failed(millis_64(), param->write.status);
          ESP_LOGW(TAG, "GATT write failed with status 0x%02X", static_cast<unsigned>(param->write.status));
          this->begin_teardown_();
        }
      }
      break;
    case ESP_GATTC_NOTIFY_EVT:
      if (param->notify.handle == this->rx_ &&
          (this->phase_ == Phase::AUTH || this->phase_ == Phase::POLL || this->phase_ == Phase::READY)) {
        if (this->write_pending_)
          this->session_.write_notification();
        MessageView message{};
        const auto result = this->reader_.feed(param->notify.value, param->notify.value_len, message);
        if (result == ReadResult::INVALID)
          this->fail_("Malformed or out-of-sequence controller frame");
        else if (result == ReadResult::COMPLETE) {
          if (this->auth_.receive(message.type, message.data, message.size))
            this->pump_();
          else
            this->fail_(this->auth_.error());
        }
      }
      break;
    default:
      break;
  }
  return true;
}

}  // namespace esphome::hcc100
