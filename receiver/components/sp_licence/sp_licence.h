#pragma once

// SkyPulse subscription check (Polar licence keys, checked straight from the
// receiver: no server of our own, no secret in the firmware).
//
//  - The owner pastes the licence key from their Polar receipt into the
//    receiver's settings page. The receiver "activates" it once (one receiver
//    per subscription) and then validates it once a day.
//  - Polar revokes the key when the subscription ends, so validation fails and,
//    after a short grace period, the receiver locks: no uploads, and displays
//    show "subscription needed" instead of the weather.
//  - Enforcement is switched on from the website (licence.json), so the beta
//    can run free and the subscription can start later without new firmware.
//  - Offline tolerance: a receiver that can't reach Polar keeps working for
//    30 days after its last successful check.

#include <atomic>
#include <mutex>
#include <string>

#include "esphome/core/component.h"
#include "esphome/core/preferences.h"
#include "esphome/components/text/text.h"
#include "esphome/components/text_sensor/text_sensor.h"

namespace esphome {
namespace sp_licence {

enum State : uint8_t {
  STATE_CHECKING = 0,  // just started, nothing known yet
  STATE_BETA,          // enforcement off: free
  STATE_ACTIVE,        // paid up
  STATE_GRACE,         // key stopped validating recently, or offline a while: still works
  STATE_NO_KEY,        // locked: no key entered
  STATE_ENDED,         // locked: subscription ended (key revoked / not found)
  STATE_IN_USE,        // locked: key already activated on another receiver
  STATE_OFFLINE,       // locked: couldn't check for too long
};

struct Saved {
  uint32_t key_hash{0};        // which key the activation belongs to
  char activation_id[40]{};    // from Polar's activate call
  uint32_t last_ok{0};         // UTC epoch of the last successful validation
  uint32_t failing_since{0};   // UTC epoch the key first failed validation (0 = not failing)
  uint8_t enforce{0};          // last value seen in licence.json
  uint8_t in_use{0};           // activation refused: limit reached
} __attribute__((packed));

class Licence : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_key_text(text::Text *t) { this->key_text_ = t; }
  void set_status_sensor(text_sensor::TextSensor *s) { this->status_ = s; }
  void set_organization_id(const std::string &id) { this->org_id_ = id; }
  void set_api_base(const std::string &url) { this->api_base_ = url; }
  void set_config_url(const std::string &url) { this->config_url_ = url; }
  void set_enforce_default(bool on) { this->enforce_default_ = on; }
  void set_renew_url(const std::string &url) { this->renew_url_ = url; }

  // The receiver should stop uploading and show the lock message
  bool locked() const;
  State state() const { return this->state_; }
  // Short wording for displays and the OLED
  const char *lock_reason() const;
  const std::string &renew_url() const { return this->renew_url_; }

  // "Move to another receiver": frees this receiver's activation
  void release();

 protected:
  static void task_(void *arg);
  void run_checks_();
  bool fetch_config_();
  int activate_(const std::string &key);
  int validate_(const std::string &key);
  int deactivate_(const std::string &key, const std::string &activation);
  void evaluate_();
  void save_();
  void publish_status_();
  static uint32_t hash_(const std::string &s);
  std::string current_key_();

  text::Text *key_text_{nullptr};
  text_sensor::TextSensor *status_{nullptr};
  std::string org_id_, api_base_, config_url_, renew_url_;
  bool enforce_default_{false};

  std::mutex mutex_;  // guards saved_ and key_
  Saved saved_;
  std::string key_;
  std::string release_key_, release_activation_;  // what "Release licence" frees
  ESPPreferenceObject pref_;

  std::atomic<bool> check_now_{true};
  std::atomic<bool> release_now_{false};
  std::atomic<bool> config_known_{false};
  std::atomic<bool> dirty_{false};
  State state_{STATE_CHECKING};
  std::string status_text_;
  uint32_t last_eval_{0};
};

}  // namespace sp_licence
}  // namespace esphome
