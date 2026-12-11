#include "wx_feed.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/components/json/json_util.h"

#include <cmath>
#include <ctime>
#include <sys/time.h>
#include <lwip/sockets.h>
#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "esp_http_client.h"
#include "esp_crt_bundle.h"

#ifdef USE_TIME_TIMEZONE
#include "esphome/components/time/posix_tz.h"
#endif

namespace esphome {
namespace wx_feed {

static const char *const TAG = "wx_feed";
static const size_t HISTORY_POINTS = 1440;  // one a minute for 24 hours
static const char *const HISTORY_KEYS[] = {"temp", "hum", "wind_avg1", "gust", "rain_rate", "rain_day", "pressure"};

void WxFeed::setup() {
  this->sock_ = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (this->sock_ < 0) {
    ESP_LOGE(TAG, "Couldn't open a socket");
    this->mark_failed();
    return;
  }
  int yes = 1;
  lwip_setsockopt(this->sock_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  lwip_setsockopt(this->sock_, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(this->port_);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (lwip_bind(this->sock_, (struct sockaddr *) &addr, sizeof(addr)) < 0) {
    ESP_LOGE(TAG, "Couldn't listen on port %u", this->port_);
    this->mark_failed();
    return;
  }
  int flags = lwip_fcntl(this->sock_, F_GETFL, 0);
  lwip_fcntl(this->sock_, F_SETFL, flags | O_NONBLOCK);
  for (const char *k : HISTORY_KEYS)
    this->history_[k].reserve(HISTORY_POINTS + 8);
  if (!this->fc_agent_.empty())
    xTaskCreate(WxFeed::forecast_task_, "forecast", 12288, this, 2, nullptr);
}

void WxFeed::dump_config() {
  ESP_LOGCONFIG(TAG, "Weather Console feed");
  ESP_LOGCONFIG(TAG, "  Port: %u", this->port_);
}

void WxFeed::loop() {
  char buf[2048];
  for (int i = 0; i < 4; i++) {
    int n = lwip_recvfrom(this->sock_, buf, sizeof(buf) - 1, 0, nullptr, nullptr);
    if (n <= 0)
      break;
    buf[n] = 0;
    this->handle_packet_(buf, n);
  }
  uint32_t now = millis();
  if (now - this->last_sun_ > 60000 || this->last_sun_ == 0) {
    this->last_sun_ = now ? now : 1;
    this->update_sun_();
  }
  if (this->fc_new_.exchange(false) || now - this->last_fc_out_ > 60000) {
    this->last_fc_out_ = now;
    this->update_forecast_outputs_();
  }
  time_t t = ::time(nullptr);
  if (t > 1700000000 && (uint32_t) (t / 60) != this->last_minute_) {
    this->last_minute_ = t / 60;
    this->record_history_();
  }
}

float WxFeed::value(const std::string &key) const {
  auto it = this->values_.find(key);
  return it == this->values_.end() ? NAN : it->second;
}

std::string WxFeed::text(const std::string &key) const {
  auto it = this->strings_.find(key);
  return it == this->strings_.end() ? std::string() : it->second;
}

const std::vector<HistPoint> &WxFeed::history(const std::string &key) const {
  static const std::vector<HistPoint> EMPTY;
  auto it = this->history_.find(key);
  return it == this->history_.end() ? EMPTY : it->second;
}

// Only changed values are passed on: the display's handlers restart animations etc.
void WxFeed::publish_(const std::string &key, float v) {
  auto old = this->values_.find(key);
  bool changed = old == this->values_.end() || (std::isnan(old->second) != std::isnan(v)) ||
                 (!std::isnan(v) && old->second != v);
  this->values_[key] = v;
  if (!changed)
    return;
  auto it = this->sensors_.find(key);
  if (it != this->sensors_.end())
    for (auto *s : it->second)
      s->publish_state(v);
}

void WxFeed::publish_text_(const std::string &key, const std::string &v) {
  auto old = this->strings_.find(key);
  bool changed = old == this->strings_.end() || old->second != v;
  this->strings_[key] = v;
  if (!changed)
    return;
  auto it = this->texts_.find(key);
  if (it != this->texts_.end())
    for (auto *s : it->second)
      s->publish_state(v);
}

void WxFeed::handle_packet_(const char *data, size_t len) {
  bool ok = json::parse_json(reinterpret_cast<const uint8_t *>(data), len, [this](JsonObject root) -> bool {
    if ((int) (root["v"] | 0) != 1)
      return false;
    std::string name = root["name"] | "";
    if (this->name_.empty()) {
      this->name_ = name;
      ESP_LOGI(TAG, "Following receiver '%s'", name.c_str());
    } else if (name != this->name_) {
      return true;  // another receiver on the same network
    }
    this->last_rx_ = millis();
    bool lock_field = false;
    for (JsonPair kv : root) {
      std::string key = kv.key().c_str();
      if (key == "locked")
        lock_field = true;
      if (key == "pressure")
        this->last_rx_press_ = millis();
      if (key == "v" || key == "name")
        continue;
      if (kv.value().is<float>() || kv.value().is<int>() || kv.value().is<long>()) {
        this->publish_(key, kv.value().as<float>());
      } else if (kv.value().is<bool>()) {
        this->publish_(key, kv.value().as<bool>() ? 1.0f : 0.0f);
      } else if (kv.value().is<const char *>()) {
        this->publish_text_(key, kv.value().as<const char *>());
      }
    }
    // Normal readings mean the receiver is licensed (or in the free beta)
    if (!lock_field)
      this->publish_("locked", 0);
    return true;
  });
  if (!ok)
    return;

  // No internet time yet: take the receiver's clock
  float t = this->value("t");
  if (!std::isnan(t) && ::time(nullptr) < 1700000000) {
    struct timeval tv {(time_t) t, 0};
    settimeofday(&tv, nullptr);
    ESP_LOGI(TAG, "Clock set from the receiver");
  }

  // Timezone follows the receiver's setting (summer time included in the offset)
  float off = this->value("utc_offset");
  if (!std::isnan(off) && (int32_t) off != this->utc_offset_) {
    this->utc_offset_ = (int32_t) off;
#ifdef USE_TIME_TIMEZONE
    time::ParsedTimezone tz{};
    tz.std_offset_seconds = -this->utc_offset_;
    tz.dst_offset_seconds = -this->utc_offset_;
    time::set_global_tz(tz);
#endif
    this->last_sun_ = 0;  // redo sunrise / sunset in local time
  }
  float lat = this->value("lat"), lon = this->value("lon");
  if (!std::isnan(lat) && !std::isnan(lon)) {
    this->fc_lat_ = lat;
    this->fc_lon_ = lon;
  }
  std::string tz = this->text("tz");
  if (!tz.empty() && tz != this->tz_) {
    this->tz_ = tz;
    setenv("TZ", tz.c_str(), 1);  // for localtime() in the charts
    tzset();
  }
}

void WxFeed::record_history_() {
  uint32_t t = ::time(nullptr);
  for (const char *k : HISTORY_KEYS) {
    float v = this->connected() ? this->value(k) : NAN;
    if (std::isnan(v))
      continue;
    auto &h = this->history_[k];
    if (h.size() >= HISTORY_POINTS)
      h.erase(h.begin(), h.begin() + (h.size() - HISTORY_POINTS + 1));
    h.push_back({t, v});
  }
}

// ---------------------------------------------------------------------------
// Sun position (NOAA's simplified algorithm, good to a fraction of a degree)

static double sun_elevation_deg(double lat, double lon, double epoch) {
  const double R = M_PI / 180.0;
  double n = epoch / 86400.0 + 2440587.5 - 2451545.0;
  double L = fmod(280.460 + 0.9856474 * n, 360.0);
  double g = fmod(357.528 + 0.9856003 * n, 360.0) * R;
  double lambda = (L + 1.915 * sin(g) + 0.020 * sin(2 * g)) * R;
  double eps = (23.439 - 0.0000004 * n) * R;
  double ra = atan2(cos(eps) * sin(lambda), cos(lambda));
  double dec = asin(sin(eps) * sin(lambda));
  double gmst = fmod(280.46061837 + 360.98564736629 * n, 360.0);
  double ha = (gmst + lon) * R - ra;
  return asin(sin(lat * R) * sin(dec) + cos(lat * R) * cos(dec) * cos(ha)) / R;
}

void WxFeed::update_sun_() {
  float lat = this->value("lat"), lon = this->value("lon");
  time_t now = ::time(nullptr);
  if (std::isnan(lat) || std::isnan(lon) || now < 1700000000)
    return;
  this->publish_("sun_elevation", roundf(sun_elevation_deg(lat, lon, now) * 10) / 10);

  // Sunrise and sunset today: scan the local day for the -0.833° crossings
  int32_t off = this->utc_offset_ == INT32_MIN ? 0 : this->utc_offset_;
  time_t local = now + off;
  time_t day0 = local - local % 86400 - off;  // local midnight, as UTC
  int rise = -1, set = -1;
  double prev = sun_elevation_deg(lat, lon, day0);
  for (int m = 2; m <= 1440; m += 2) {
    double e = sun_elevation_deg(lat, lon, day0 + m * 60);
    if (prev < -0.833 && e >= -0.833 && rise < 0)
      rise = m;
    if (prev >= -0.833 && e < -0.833 && set < 0)
      set = m;
    prev = e;
  }
  char buf[16];
  auto hm = [](int m, char *out) {
    if (m < 0)
      snprintf(out, 6, "--:--");
    else
      snprintf(out, 6, "%02d:%02d", (m / 60) % 24, m % 60);
  };
  char a[8], b[8];
  hm(rise, a);
  hm(set, b);
  snprintf(buf, sizeof(buf), "%s|%s", a, b);
  this->publish_text_("sun_times", buf);
}

// ---------------------------------------------------------------------------
// Forecast from MET Norway (api.met.no, free, worldwide, CC BY 4.0: the
// screen credits it). Their terms: identify the app in the User-Agent, send
// If-Modified-Since, don't poll more often than the data changes, and use at
// most 4 decimals of latitude / longitude (2 are sent here, about 1 km).

static int64_t days_from_civil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned) (y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t) doe - 719468;
}

static uint32_t parse_iso_utc(const char *s) {
  int y, mo, d, h, mi;
  if (s == nullptr || sscanf(s, "%d-%d-%dT%d:%d", &y, &mo, &d, &h, &mi) != 5)
    return 0;
  return (uint32_t) (days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60);
}

struct FetchCtx {
  std::string body;
  std::string last_modified;
};

static esp_err_t fc_http_event(esp_http_client_event_t *e) {
  auto *ctx = static_cast<FetchCtx *>(e->user_data);
  if (e->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(e->header_key, "Last-Modified") == 0)
    ctx->last_modified = e->header_value;
  else if (e->event_id == HTTP_EVENT_ON_DATA && ctx->body.size() + e->data_len < 400000)
    ctx->body.append(static_cast<const char *>(e->data), e->data_len);
  return ESP_OK;
}

void WxFeed::forecast_task_(void *arg) {
  auto *self = static_cast<WxFeed *>(arg);
  vTaskDelay(pdMS_TO_TICKS(20000));  // let Wi-Fi and the clock settle
  uint32_t wait_s = 60;
  for (;;) {
    float lat = self->fc_lat_, lon = self->fc_lon_;
    if (std::isnan(lat) || std::isnan(lon) || ::time(nullptr) < 1700000000) {
      wait_s = 60;  // the receiver hasn't sent a location yet
    } else {
      bool ok = self->fetch_forecast_(lat, lon);
      // New data appears about hourly; check every 30 min (cheap with
      // If-Modified-Since), back off to 10 min after a failure
      wait_s = ok ? 1800 + (esp_random() % 120) : 600;
    }
    vTaskDelay(pdMS_TO_TICKS(wait_s * 1000));
  }
}

bool WxFeed::fetch_forecast_(float lat, float lon) {
  char url[128];
  snprintf(url, sizeof(url), "https://api.met.no/weatherapi/locationforecast/2.0/compact?lat=%.2f&lon=%.2f", lat, lon);
  FetchCtx ctx;
  ctx.body.reserve(96 * 1024);
  esp_http_client_config_t cfg{};
  cfg.url = url;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.event_handler = fc_http_event;
  cfg.user_data = &ctx;
  cfg.timeout_ms = 20000;
  cfg.buffer_size = 2048;
  cfg.user_agent = this->fc_agent_.c_str();
  esp_http_client_handle_t cl = esp_http_client_init(&cfg);
  if (cl == nullptr)
    return false;
  if (!this->fc_last_modified_.empty())
    esp_http_client_set_header(cl, "If-Modified-Since", this->fc_last_modified_.c_str());
  esp_err_t err = esp_http_client_perform(cl);
  int status = esp_http_client_get_status_code(cl);
  esp_http_client_cleanup(cl);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "Forecast: can't connect (%s)", esp_err_to_name(err));
    return false;
  }
  if (status == 304) {
    std::lock_guard<std::mutex> lock(this->fc_mutex_);
    this->fc_fetched_ = ::time(nullptr);
    return true;
  }
  if (status != 200) {
    ESP_LOGW(TAG, "Forecast: error %d", status);
    if (status == 403)
      ESP_LOGW(TAG, "Forecast refused: check the User-Agent identifies the product and a contact");
    return false;
  }

  JsonDocument filter;
  JsonObject f = filter["properties"]["timeseries"].add<JsonObject>();
  f["time"] = true;
  f["data"]["instant"]["details"]["air_temperature"] = true;
  f["data"]["instant"]["details"]["air_pressure_at_sea_level"] = true;
  f["data"]["next_1_hours"]["summary"]["symbol_code"] = true;
  f["data"]["next_1_hours"]["details"]["precipitation_amount"] = true;
  f["data"]["next_6_hours"]["summary"]["symbol_code"] = true;
  f["data"]["next_6_hours"]["details"]["precipitation_amount"] = true;
  JsonDocument doc;
  DeserializationError je = deserializeJson(doc, ctx.body, DeserializationOption::Filter(filter));
  if (je) {
    ESP_LOGW(TAG, "Forecast: unreadable reply (%s)", je.c_str());
    return false;
  }
  std::vector<FcPoint> pts;
  JsonArray series = doc["properties"]["timeseries"];
  for (JsonObject e : series) {
    FcPoint p{};
    p.t = parse_iso_utc(e["time"] | "");
    if (p.t == 0)
      continue;
    JsonObject d = e["data"];
    p.temp = d["instant"]["details"]["air_temperature"] | NAN;
    p.press = d["instant"]["details"]["air_pressure_at_sea_level"] | NAN;
    p.rain1 = d["next_1_hours"]["details"]["precipitation_amount"] | NAN;
    p.rain6 = d["next_6_hours"]["details"]["precipitation_amount"] | NAN;
    snprintf(p.sym1, sizeof(p.sym1), "%s", (const char *) (d["next_1_hours"]["summary"]["symbol_code"] | ""));
    snprintf(p.sym6, sizeof(p.sym6), "%s", (const char *) (d["next_6_hours"]["summary"]["symbol_code"] | ""));
    pts.push_back(p);
  }
  if (pts.empty())
    return false;
  ESP_LOGI(TAG, "Forecast updated (%u periods)", (unsigned) pts.size());
  {
    std::lock_guard<std::mutex> lock(this->fc_mutex_);
    this->fc_points_.swap(pts);
    this->fc_fetched_ = ::time(nullptr);
  }
  this->fc_last_modified_ = ctx.last_modified;
  this->fc_new_ = true;
  return true;
}

// MET Norway symbol -> the condition names the screen uses
static std::string condition_of(const char *sym) {
  std::string s = sym;
  if (s.empty())
    return "";
  bool night = s.find("_night") != std::string::npos;
  size_t u = s.find('_');
  std::string b = s.substr(0, u);
  if (b == "clearsky")
    return night ? "clear-night" : "sunny";
  if (b == "fair" || b == "partlycloudy")
    return "partlycloudy";
  if (b == "cloudy")
    return "cloudy";
  if (b == "fog")
    return "fog";
  if (b.find("thunder") != std::string::npos)
    return "lightning-rainy";
  if (b.find("sleet") != std::string::npos)
    return "snowy-rainy";
  if (b.find("snow") != std::string::npos)
    return "snowy";
  if (b.find("heavyrain") == 0)
    return "pouring";
  if (b.find("rain") != std::string::npos)
    return "rainy";
  return "cloudy";
}

void WxFeed::update_forecast_outputs_() {
  std::vector<FcPoint> pts;
  uint32_t fetched;
  {
    std::lock_guard<std::mutex> lock(this->fc_mutex_);
    pts = this->fc_points_;
    fetched = this->fc_fetched_;
  }
  uint32_t now = ::time(nullptr);
  this->update_model_pressure_(pts, fetched, now);
  if (pts.empty() || now < 1700000000 || now - fetched > 6 * 3600) {
    // No forecast, or too old to trust: the screen falls back to the station alone
    this->publish_text_("condition", "");
    this->publish_text_("forecast", "");
    this->publish_text_("rain_alert", "");
    return;
  }
  const int32_t off = this->utc_offset_ == INT32_MIN ? 0 : this->utc_offset_;
  auto local_day = [off](uint32_t t) { return (int64_t) ((int64_t) t + off) / 86400; };
  auto local_hour = [off](uint32_t t) { return (int) ((((int64_t) t + off) % 86400) / 3600); };

  // Now: the hour we're in
  std::string cond;
  for (const auto &p : pts) {
    if (p.t + 3600 <= now)
      continue;
    cond = condition_of(p.sym1[0] ? p.sym1 : p.sym6);
    break;
  }
  this->publish_text_("condition", cond);

  // Rain due in the next 3 hours (the screen ignores this while it's raining)
  std::string alert;
  for (const auto &p : pts) {
    if (p.t + 3600 <= now)
      continue;
    if (p.t > now + 3 * 3600 || std::isnan(p.rain1))
      break;
    if (p.rain1 >= 0.2f) {
      if (p.t <= now + 900) {
        alert = "soon";
      } else {
        char b[8];
        snprintf(b, sizeof(b), "%02d:00", local_hour(p.t));
        alert = b;
      }
      break;
    }
  }
  this->publish_text_("rain_alert", alert);

  // Four days: "Today|cloudy|10|8|0.7;Fri|..."
  static const char *const WD[] = {"Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed"};
  const int64_t today = local_day(now);
  std::string out;
  for (int d = 0; d < 4; d++) {
    float hi = -1000, lo = 1000, rain = 0;
    uint32_t covered = 0;
    const FcPoint *best = nullptr;
    int best_dist = 99;
    for (const auto &p : pts) {
      if (local_day(p.t) != today + d || p.t + 3600 <= now)
        continue;
      if (!std::isnan(p.temp)) {
        hi = std::max(hi, p.temp);
        lo = std::min(lo, p.temp);
      }
      if (p.t >= covered) {
        if (!std::isnan(p.rain1)) {
          rain += p.rain1;
          covered = p.t + 3600;
        } else if (!std::isnan(p.rain6)) {
          rain += p.rain6;
          covered = p.t + 6 * 3600;
        }
      }
      // The day's look: the six hours around midday (or what's left of today)
      int dist = abs(local_hour(p.t) - 12);
      if ((p.sym6[0] || p.sym1[0]) && dist < best_dist) {
        best_dist = dist;
        best = &p;
      }
    }
    if (best == nullptr || hi < -999)
      break;
    std::string c = condition_of(best->sym6[0] ? best->sym6 : best->sym1);
    if (c == "clear-night")
      c = "sunny";
    char item[64];
    snprintf(item, sizeof(item), "%s%s|%s|%.0f|%.0f|%.1f", d ? ";" : "", d == 0 ? "Today" : WD[(today + d) % 7],
             c.c_str(), hi, lo, rain);
    out += item;
  }
  this->publish_text_("forecast", out);
}

}  // namespace wx_feed
}  // namespace esphome

// ---------------------------------------------------------------------------
// Pressure without a barometer. Davis keeps its barometer in the indoor console,
// so it never comes over the radio. Unless the receiver has a BME280, show MET
// Norway's modelled sea-level pressure for this location instead, marked as such
// (pressure_source 1). It is for the screen only: the receiver never uploads it.

namespace esphome {
namespace wx_feed {

void WxFeed::update_model_pressure_(const std::vector<FcPoint> &pts, uint32_t fetched, uint32_t now) {
  if (this->last_rx_press_ != 0 && millis() - this->last_rx_press_ < 120000) {
    this->publish_("pressure_source", 0);  // the receiver's own sensor
    return;
  }
  float p = NAN;
  if (now >= 1700000000 && now - fetched <= 6 * 3600) {
    for (size_t i = 0; i < pts.size(); i++) {
      const FcPoint &a = pts[i];
      if (std::isnan(a.press))
        continue;
      if (a.t > now) {
        if (i == 0 && a.t - now <= 3600)
          p = a.press;  // the series starts at the coming hour
        break;
      }
      if (i + 1 < pts.size() && pts[i + 1].t > now && !std::isnan(pts[i + 1].press) && pts[i + 1].t - a.t <= 6 * 3600) {
        float k = float(now - a.t) / float(pts[i + 1].t - a.t);
        p = a.press + (pts[i + 1].press - a.press) * k;
        break;
      }
      if (now - a.t <= 3600)
        p = a.press;
    }
  }
  if (std::isnan(p)) {
    this->publish_("pressure", NAN);
    this->publish_("pressure_change", NAN);
    this->publish_("pressure_source", NAN);
    return;
  }
  // 3-hour tendency from what this screen has shown, once it has 3 hours of it
  float change = NAN;
  auto it = this->history_.find("pressure");
  if (it != this->history_.end()) {
    for (const HistPoint &h : it->second) {
      if (h.t + 3 * 3600 + 120 < now)
        continue;  // older than 3 hours
      if (h.t + 3 * 3600 <= now + 600)
        change = p - h.v;
      break;
    }
  }
  this->publish_("pressure", roundf(p * 10) / 10);
  this->publish_("pressure_change", std::isnan(change) ? NAN : roundf(change * 10) / 10);
  this->publish_("pressure_source", 1);
}

}  // namespace wx_feed
}  // namespace esphome
