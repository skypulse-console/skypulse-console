#include "sp_licence.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <ctime>
#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "esp_http_client.h"
#include "esp_crt_bundle.h"

namespace esphome {
namespace sp_licence {

static const char *const TAG = "licence";
static const uint32_t DAY = 86400;
static const uint32_t CHECK_EVERY_S = DAY;            // routine validation
static const uint32_t RECHECK_FAILING_S = 6 * 3600;   // while the key is failing
static const uint32_t GRACE_FAILING_S = 3 * DAY;      // key revoked -> still works this long
static const uint32_t WARN_OFFLINE_S = 7 * DAY;       // no successful check -> warn
static const uint32_t LOCK_OFFLINE_S = 30 * DAY;      // no successful check -> lock

static bool clock_ok(uint32_t t) { return t > 1700000000; }

// ---------------------------------------------------------------------------

void Licence::setup() {
  this->pref_ = global_preferences->make_preference<Saved>(0x5C11CE01);
  if (!this->pref_.load(&this->saved_)) {
    this->saved_ = Saved{};
    this->saved_.enforce = this->enforce_default_;
  }
  if (this->key_text_ != nullptr) {
    this->key_ = this->current_key_();
    this->key_text_->add_on_state_callback([this](const std::string &) {
      {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->key_ = this->current_key_();
      }
      this->check_now_ = true;
    });
  }
  xTaskCreatePinnedToCore(Licence::task_, "licence", 8192, this, 1, nullptr, 0);
  this->evaluate_();
}

void Licence::dump_config() {
  ESP_LOGCONFIG(TAG, "SkyPulse licence");
  ESP_LOGCONFIG(TAG, "  Enforced: %s", this->saved_.enforce ? "yes" : "no (beta)");
}

std::string Licence::current_key_() {
  if (this->key_text_ == nullptr)
    return "";
  std::string k = this->key_text_->state;
  // Pasted keys often carry spaces or a line break
  size_t a = k.find_first_not_of(" \t\r\n"), b = k.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? "" : k.substr(a, b - a + 1);
}

uint32_t Licence::hash_(const std::string &s) {
  uint32_t h = 2166136261u;  // FNV-1a
  for (unsigned char c : s)
    h = (h ^ c) * 16777619u;
  return h ? h : 1;
}

// Frees this receiver's activation so the key can be used on another one, and
// clears the key here so it isn't activated again
void Licence::release() {
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->release_key_ = this->key_;
    this->release_activation_ = this->saved_.activation_id;
  }
  this->release_now_ = true;
  if (this->key_text_ != nullptr)
    this->key_text_->make_call().set_value("").perform();
}

void Licence::loop() {
  uint32_t now = millis();
  if (this->dirty_.exchange(false)) {
    this->save_();
    this->last_eval_ = 0;
  }
  if (now - this->last_eval_ > 5000 || this->last_eval_ == 0) {
    this->last_eval_ = now ? now : 1;
    this->evaluate_();
  }
}

void Licence::save_() {
  std::lock_guard<std::mutex> lock(this->mutex_);
  this->pref_.save(&this->saved_);
}

// ---------------------------------------------------------------------------
// Decide the state from what's been saved (runs in the main loop)

void Licence::evaluate_() {
  Saved s;
  std::string key;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    s = this->saved_;
    key = this->key_;
  }
  uint32_t now = ::time(nullptr);
  bool have_key = !key.empty();
  bool matched = have_key && s.key_hash == hash_(key);
  State st;
  if (!have_key) {
    st = STATE_NO_KEY;
  } else if (matched && s.in_use) {
    st = STATE_IN_USE;
  } else if (matched && s.failing_since != 0) {
    st = clock_ok(now) && now - s.failing_since > GRACE_FAILING_S ? STATE_ENDED : STATE_GRACE;
  } else if (!matched || s.activation_id[0] == 0 || s.last_ok == 0) {
    st = STATE_CHECKING;
  } else if (!clock_ok(now)) {
    st = STATE_ACTIVE;  // no clock yet: don't lock on that alone
  } else if (now - s.last_ok > LOCK_OFFLINE_S) {
    st = STATE_OFFLINE;
  } else if (now - s.last_ok > WARN_OFFLINE_S) {
    st = STATE_GRACE;
  } else {
    st = STATE_ACTIVE;
  }
  // During the beta nothing locks; a paying customer still sees "active"
  if (!s.enforce && st != STATE_ACTIVE)
    st = STATE_BETA;
  if (st != this->state_) {
    ESP_LOGI(TAG, "Licence state %u -> %u", this->state_, st);
    this->state_ = st;
  }
  this->publish_status_();
}

bool Licence::locked() const {
  switch (this->state_) {
    case STATE_NO_KEY:
    case STATE_ENDED:
    case STATE_IN_USE:
    case STATE_OFFLINE:
    case STATE_CHECKING:
      return this->saved_.enforce;
    default:
      return false;
  }
}

const char *Licence::lock_reason() const {
  switch (this->state_) {
    case STATE_NO_KEY:
      return "Enter your licence key";
    case STATE_ENDED:
      return "Subscription ended";
    case STATE_IN_USE:
      return "Key used on another receiver";
    case STATE_OFFLINE:
      return "Can't check the licence";
    case STATE_CHECKING:
      return "Checking the licence";
    default:
      return "";
  }
}

void Licence::publish_status_() {
  if (this->status_ == nullptr)
    return;
  Saved s;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    s = this->saved_;
  }
  auto date = [](uint32_t t) {
    char b[16];
    time_t tt = t;
    struct tm tm;
    localtime_r(&tt, &tm);
    strftime(b, sizeof(b), "%e %b", &tm);
    return std::string(b[0] == ' ' ? b + 1 : b);
  };
  std::string text;
  switch (this->state_) {
    case STATE_BETA:
      text = "Free during the beta. No licence key needed yet.";
      break;
    case STATE_ACTIVE:
      text = s.enforce ? "Active. Last checked " + date(s.last_ok) + "." : "Active (free during the beta).";
      break;
    case STATE_GRACE:
      if (s.failing_since != 0)
        text = "Subscription not active. SkyPulse stops on " + date(s.failing_since + GRACE_FAILING_S) +
               " unless it's renewed: " + this->renew_url_;
      else
        text = "Can't reach the licence server since " + date(s.last_ok) +
               ". SkyPulse stops after 30 days without a check.";
      break;
    case STATE_NO_KEY:
      text = "Enter the licence key from your SkyPulse Console receipt. Get one at " + this->renew_url_;
      break;
    case STATE_ENDED:
      text = "Subscription ended or key not recognised. Renew at " + this->renew_url_;
      break;
    case STATE_IN_USE:
      text = "This key is already in use on another receiver. Press 'Release licence' on that receiver, "
             "or remove it in your Polar account, then press Restart here.";
      break;
    case STATE_OFFLINE:
      text = "Couldn't check the licence for 30 days. Check this receiver's internet connection.";
      break;
    default:
      text = "Checking the licence...";
  }
  if (text != this->status_text_) {
    this->status_text_ = text;
    this->status_->publish_state(text);
  }
}

// ---------------------------------------------------------------------------
// Network side (own task: HTTPS calls take seconds)

struct Reply {
  int status{-1};
  std::string body;
};

static esp_err_t on_http(esp_http_client_event_t *e) {
  auto *r = static_cast<Reply *>(e->user_data);
  if (e->event_id == HTTP_EVENT_ON_DATA && r->body.size() + e->data_len < 8192)
    r->body.append(static_cast<const char *>(e->data), e->data_len);
  return ESP_OK;
}

static Reply http(const std::string &url, const std::string *json_body) {
  Reply r;
  esp_http_client_config_t cfg{};
  cfg.url = url.c_str();
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.event_handler = on_http;
  cfg.user_data = &r;
  cfg.timeout_ms = 15000;
  cfg.method = json_body ? HTTP_METHOD_POST : HTTP_METHOD_GET;
  cfg.user_agent = "SkyPulse";
  esp_http_client_handle_t c = esp_http_client_init(&cfg);
  if (c == nullptr)
    return r;
  if (json_body) {
    esp_http_client_set_header(c, "Content-Type", "application/json");
    esp_http_client_set_header(c, "Accept", "application/json");
    esp_http_client_set_post_field(c, json_body->c_str(), json_body->size());
  }
  if (esp_http_client_perform(c) == ESP_OK)
    r.status = esp_http_client_get_status_code(c);
  esp_http_client_cleanup(c);
  return r;
}

static std::string body_of(std::initializer_list<std::pair<const char *, std::string>> fields) {
  JsonDocument doc;
  for (auto &f : fields)
    doc[f.first] = f.second;
  std::string out;
  serializeJson(doc, out);
  return out;
}

bool Licence::fetch_config_() {
  Reply r = http(this->config_url_, nullptr);
  if (r.status != 200)
    return false;
  JsonDocument doc;
  if (deserializeJson(doc, r.body))
    return false;
  bool enforce = doc["enforce"] | false;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (this->saved_.enforce != enforce) {
      ESP_LOGI(TAG, "Subscription enforcement %s", enforce ? "on" : "off");
      this->saved_.enforce = enforce;
      this->dirty_ = true;
    }
  }
  this->config_known_ = true;
  return true;
}

int Licence::activate_(const std::string &key) {
  std::string body = body_of({{"key", key}, {"organization_id", this->org_id_}, {"label", App.get_name()}});
  Reply r = http(this->api_base_ + "/v1/customer-portal/license-keys/activate", &body);
  std::lock_guard<std::mutex> lock(this->mutex_);
  Saved &s = this->saved_;
  if (r.status == 200) {
    JsonDocument doc;
    if (deserializeJson(doc, r.body) || !doc["id"].is<const char *>())
      return -1;
    s.key_hash = hash_(key);
    snprintf(s.activation_id, sizeof(s.activation_id), "%s", doc["id"].as<const char *>());
    s.last_ok = ::time(nullptr);
    s.failing_since = 0;
    s.in_use = 0;
    this->dirty_ = true;
    ESP_LOGI(TAG, "Licence key activated");
  } else if (r.status == 403 || r.status == 404 || r.status == 422) {
    // 403 is "not permitted": either the activation limit or a revoked key
    bool limit = r.status == 403 && r.body.find("limit") != std::string::npos;
    s.key_hash = hash_(key);
    s.activation_id[0] = 0;
    s.in_use = limit;
    if (!limit && s.failing_since == 0)
      s.failing_since = clock_ok(::time(nullptr)) ? ::time(nullptr) : 1;
    this->dirty_ = true;
    ESP_LOGW(TAG, "Licence key refused (%d)", r.status);
  } else {
    ESP_LOGW(TAG, "Licence server unreachable (%d)", r.status);
  }
  return r.status;
}

int Licence::validate_(const std::string &key) {
  std::string activation;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    activation = this->saved_.activation_id;
  }
  std::string body = body_of({{"key", key}, {"organization_id", this->org_id_}, {"activation_id", activation}});
  Reply r = http(this->api_base_ + "/v1/customer-portal/license-keys/validate", &body);
  std::lock_guard<std::mutex> lock(this->mutex_);
  Saved &s = this->saved_;
  if (r.status == 200) {
    JsonDocument doc;
    bool granted = !deserializeJson(doc, r.body) && doc["status"] == "granted";
    if (granted) {
      s.last_ok = ::time(nullptr);
      s.failing_since = 0;
      this->dirty_ = true;
      return 200;
    }
  }
  if (r.status == 200 || r.status == 404) {
    // Revoked, disabled, unknown, or this activation was removed
    if (s.failing_since == 0) {
      s.failing_since = clock_ok(::time(nullptr)) ? ::time(nullptr) : 1;
      this->dirty_ = true;
    }
    ESP_LOGW(TAG, "Licence not valid");
    return 404;
  }
  ESP_LOGW(TAG, "Licence server unreachable (%d)", r.status);
  return r.status;
}

int Licence::deactivate_(const std::string &key, const std::string &activation) {
  std::string body = body_of({{"key", key}, {"organization_id", this->org_id_}, {"activation_id", activation}});
  Reply r = http(this->api_base_ + "/v1/customer-portal/license-keys/deactivate", &body);
  return r.status;
}

void Licence::run_checks_() {
  this->fetch_config_();
  std::string key;
  Saved s;
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    key = this->key_;
    s = this->saved_;
  }
  if (key.empty() || this->org_id_.empty())
    return;
  bool matched = s.key_hash == hash_(key);
  if (matched && s.activation_id[0] != 0) {
    this->validate_(key);
    return;
  }
  // New key, or an earlier activation that never succeeded
  this->activate_(key);
}

void Licence::task_(void *arg) {
  auto *self = static_cast<Licence *>(arg);
  vTaskDelay(pdMS_TO_TICKS(15000));  // Wi-Fi and the clock first
  uint32_t next = 0;                 // UTC epoch of the next routine check
  for (;;) {
    uint32_t now = ::time(nullptr);
    if (self->release_now_.exchange(false)) {
      std::string key, activation;
      {
        std::lock_guard<std::mutex> lock(self->mutex_);
        key = self->release_key_;
        activation = self->release_activation_;
      }
      int st = activation.empty() ? 204 : self->deactivate_(key, activation);
      if (st == 204 || st == 404) {
        std::lock_guard<std::mutex> lock(self->mutex_);
        self->saved_.activation_id[0] = 0;
        self->saved_.key_hash = 0;
        self->saved_.last_ok = 0;
        self->saved_.in_use = 0;
        self->saved_.failing_since = 0;
        self->dirty_ = true;
        ESP_LOGI(TAG, "Licence released from this receiver");
      } else {
        ESP_LOGW(TAG, "Couldn't release the licence (%d)", st);
      }
      next = now + 60;
    } else if (clock_ok(now) && (self->check_now_.exchange(false) || now >= next)) {
      self->run_checks_();
      bool failing;
      {
        std::lock_guard<std::mutex> lock(self->mutex_);
        failing = self->saved_.failing_since != 0 || self->saved_.last_ok == 0;
      }
      next = now + (failing ? RECHECK_FAILING_S : CHECK_EVERY_S) + esp_random() % 1800;
    }
    vTaskDelay(pdMS_TO_TICKS(5000));
  }
}

}  // namespace sp_licence
}  // namespace esphome
