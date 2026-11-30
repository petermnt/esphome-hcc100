#include "hcc100.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <nvs.h>
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#if defined(USE_HCC100_AUTO_NAMES) && defined(USE_API)
#include "esphome/components/api/api_connection.h"
#include "esphome/components/api/api_server.h"
#endif

namespace esphome::hcc100 {
using esp32_ble_tracker::ClientState;
static const char *const TAG = "hcc100";
static constexpr const char *NVS_NAMESPACE = "hcc100";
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
  std::snprintf(this->nvs_key_, sizeof(this->nvs_key_), "%012llx",
                static_cast<unsigned long long>(this->get_address()));
  this->pin_store_ok_ = this->load_pin_();
#ifdef USE_HCC100_AUTO_NAMES
  this->restore_zone_names_();
#endif
  this->idle_status_();
  this->set_interval("clock", 1000, [this]() { this->idle_status_(); });
}

#ifdef USE_HCC100_AUTO_NAMES
void Hcc100::restore_zone_names_() {
  nvs_handle_t handle;
  auto err = nvs_open(NAMES_NAMESPACE, NVS_READONLY, &handle);
  if (err == ESP_OK) {
    std::array<uint8_t, ZoneNames::MAX_BLOB_SIZE> data;
    size_t size = data.size();
    err = nvs_get_blob(handle, this->nvs_key_, data.data(), &size);
    nvs_close(handle);
    if (err == ESP_OK && this->names_.decode(data.data(), size)) {
      this->apply_zone_names_();
      return;
    }
  }
  if (err != ESP_ERR_NVS_NOT_FOUND)
    ESP_LOGW(TAG, "Could not restore room names; waiting for controller discovery");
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
  if (!changed || !this->apply_zone_names_())
    return;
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
  if (this->explicit_pin_) {
    this->pinned_ = true;
    return true;
  }
  nvs_handle_t handle;
  auto err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
  if (err == ESP_ERR_NVS_NOT_FOUND)
    return true;  // First enrollment.
  if (err != ESP_OK)
    return false;
  size_t size = this->pin_.size();
  err = nvs_get_blob(handle, this->nvs_key_, this->pin_.data(), &size);
  nvs_close(handle);
  if (err == ESP_ERR_NVS_NOT_FOUND)
    return true;
  this->pinned_ = err == ESP_OK && size == this->pin_.size();
  return this->pinned_;  // A damaged or unreadable pin must not trigger re-enrollment.
}

bool Hcc100::save_pin_() {
  if (this->pinned_)
    return true;
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    return false;
  auto err = nvs_set_blob(handle, this->nvs_key_, this->auth_.fingerprint(), this->pin_.size());
  if (err == ESP_OK)
    err = nvs_commit(handle);
  nvs_close(handle);
  if (err != ESP_OK)
    return false;
  std::copy_n(this->auth_.fingerprint(), this->pin_.size(), this->pin_.begin());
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

void Hcc100::idle_status_() {
  if (this->phase_ != Phase::WAIT || this->cooldown_)
    return;
  if (!this->pin_store_ok_)
    this->status_("Certificate storage unavailable");
  else if (!clock_set())
    this->status_("Waiting for clock");
  else
    this->status_("Waiting for controller button");
}

bool Hcc100::parse_device(const esp32_ble_tracker::ESPBTDevice &device) {
  if (this->phase_ != Phase::WAIT || this->cooldown_ || !this->pin_store_ok_ || !clock_set() ||
      !BLEClientBase::parse_device(device))
    return false;
  // The base client matched our configured MAC and retained its advertised address type.
  this->phase_ = Phase::OPEN;
  this->status_("Controller found - confirm on controller");
  this->set_timeout("handshake", ATTEMPT_MS, [this]() { this->fail_("Connection or handshake timed out"); });
  return true;
}

void Hcc100::end_attempt_() {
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
  this->phase_ = Phase::WAIT;
  this->cooldown_ = true;
  this->status_("Disconnected - waiting to retry");
  this->set_timeout("retry", RETRY_MS, [this]() {
    this->cooldown_ = false;
    this->idle_status_();
  });
}

void Hcc100::fail_(const char *reason) {
  ESP_LOGW(TAG, "%s", reason);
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
  if (this->phase_ == Phase::READY || this->phase_ == Phase::POLL)
    this->invalidate();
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
    if (!this->save_pin_()) {
      this->fail_("Could not persist the authenticated controller certificate");
      return;
    }
    this->cancel_timeout("handshake");
    this->phase_ = Phase::READY;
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
        this->write_pending_ = false;
        if (param->write.status == ESP_GATT_OK)
          this->pump_();
        else
          this->fail_("Controller rejected a GATT write");
      }
      break;
    case ESP_GATTC_NOTIFY_EVT:
      if (param->notify.handle == this->rx_ &&
          (this->phase_ == Phase::AUTH || this->phase_ == Phase::POLL || this->phase_ == Phase::READY)) {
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
