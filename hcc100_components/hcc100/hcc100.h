#pragma once

#include <array>
#include <vector>

#include "auth_session.h"
#include "discovery.h"
#include "framing.h"
#include "session_diagnostics.h"
#include "zone_entities.h"
#include "esphome/components/esp32_ble_client/ble_client_base.h"
#include "esphome/components/text_sensor/text_sensor.h"

namespace esphome::hcc100 {

struct Diagnostics {
  text_sensor::TextSensor *last_disconnect_reason{};
  text_sensor::TextSensor *last_failed_request{};
  sensor::Sensor *last_session_duration{};
  sensor::Sensor *successful_polls{};
  sensor::Sensor *esp32_uptime{};
  sensor::Sensor *connected_rssi{};
  sensor::Sensor *supervision_timeout{};
};

class Hcc100 : public esp32_ble_client::BLEClientBase, public ZoneEntities {
 public:
  void setup() override;
  bool parse_device(const esp32_ble_tracker::ESPBTDevice &device) override;
  void set_state(esp32_ble_tracker::ClientState state) override;
  void gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) override;
  bool gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                           esp_ble_gattc_cb_param_t *param) override;

  void set_configured_pin(std::array<uint8_t, 32> pin) {
    this->pin_ = pin;
    this->explicit_pin_ = true;
  }
  void set_status_sensor(text_sensor::TextSensor *sensor) { this->status_sensor_ = sensor; }
  void enable_scan_pause(bool continuous) {
    this->pause_scan_enabled_ = true;
    this->continuous_scan_ = continuous;
  }
  void set_poll_interval(uint32_t interval_ms) { this->poll_interval_ms_ = interval_ms; }
  void set_diagnostics(Diagnostics diagnostics) { this->diagnostics_ = diagnostics; }

 private:
  enum class Phase { WAIT, OPEN, DISCOVER, SUBSCRIBE, AUTH, READY, POLL, TEARDOWN };
  void idle_status_();
  void pause_scan_if_authenticated_();
  void finish_discovery_();
  void start_pairing_window_();
  void status_(const char *text);
  void fail_(const char *reason);
  void begin_teardown_();
  void end_attempt_();
  void subscribe_();
  void pump_();
  void start_poll_();
  void finish_exchange_();
  void stop_polling_();
  void record_disconnect_(const char *reason);
  void publish_disconnect_(const DisconnectRecord &record);
  void publish_uptime_();
  void sample_link_();
  bool restore_target_();
  void set_target_(uint64_t address);
  bool select_candidate_(uint64_t address);
  void release_candidate_();
  bool load_pin_();
  bool save_authenticated_target_();
#ifdef USE_HCC100_AUTO_NAMES
  bool restore_zone_names_();
  void update_zone_names_(const PollSnapshot &snapshot);
  bool save_zone_names_();
  uint32_t names_checked_ms_{};
  bool refresh_names_next_{true};
  bool reading_names_{};
  bool last_name_read_rejected_{};
  bool names_dirty_{};
  bool restored_inventory_{};
#endif

  Phase phase_{Phase::WAIT};
  ControllerDiscovery discovery_;
  bool cooldown_{false};
  bool pause_scan_enabled_{false};
  bool continuous_scan_{false};
  bool resume_scan_{false};
  bool pin_store_ok_{false};
  bool explicit_pin_{false};
  bool pinned_{false};
  bool provisional_{false};
  bool write_pending_{false};
  bool rssi_pending_{false};
  uint32_t poll_interval_ms_{15000};
  uint32_t poll_started_ms_{0};
  uint16_t tx_{0};
  uint16_t rx_{0};
  uint16_t cccd_{0};
  text_sensor::TextSensor *status_sensor_{nullptr};
  const char *last_status_{nullptr};
  char nvs_key_[13]{};
  std::array<uint8_t, 32> pin_{};
  AuthSession auth_;
  Diagnostics diagnostics_;
  SessionDiagnostics session_;
  std::array<uint8_t, AuthSession::MAX_MESSAGE_SIZE> input_{};
  FrameReader reader_{input_.data(), input_.size()};
  FrameWriter writer_;
  Frame frame_;
  std::vector<uint8_t> outbound_;
};

}  // namespace esphome::hcc100
