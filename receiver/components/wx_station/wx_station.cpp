#include "wx_station.h"
#include "esphome/components/network/util.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include <cmath>
#include <cctype>
#include <cstring>

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <lwip/sockets.h>

#ifdef USE_TIME_TIMEZONE
#include "esphome/components/time/posix_tz.h"
#endif

namespace esphome {
namespace wx_station {

static const char *const TAG = "wx_station";
static const char *const SOFTWARE = "SkyPulse";
static const char *const SERVICE_NAMES[NUM_SERVICES] = {"Weather Underground", "Weathercloud", "WOW", "PWSWeather"};
// Seconds between uploads. WU takes "RapidFire" updates; free Weathercloud accounts
// accept one reading per 10 minutes.
static const uint32_t INTERVAL_S[NUM_SERVICES] = {5, 600, 300, 300};

// ---------------------------------------------------------------------------
// Timezones (the option names must match the settings page select)
// POSIX offsets: seconds west of UTC.
struct TzDef {
  const char *name;
  const char *posix;
  int32_t std_off, dst_off;
  uint8_t sm, sw, sd;  // DST start: month, week (5 = last), weekday (0 = Sunday)
  int32_t st;          // seconds after midnight
  uint8_t em, ew, ed;
  int32_t et;
};
static const TzDef TIMEZONES[] = {
    {"UK, Ireland, Portugal", "GMT0BST,M3.5.0/1,M10.5.0", 0, -3600, 3, 5, 0, 3600, 10, 5, 0, 7200},
    {"Central Europe", "CET-1CEST,M3.5.0,M10.5.0/3", -3600, -7200, 3, 5, 0, 7200, 10, 5, 0, 10800},
    {"Eastern Europe", "EET-2EEST,M3.5.0/3,M10.5.0/4", -7200, -10800, 3, 5, 0, 10800, 10, 5, 0, 14400},
    {"US Eastern", "EST5EDT,M3.2.0,M11.1.0", 18000, 14400, 3, 2, 0, 7200, 11, 1, 0, 7200},
    {"US Central", "CST6CDT,M3.2.0,M11.1.0", 21600, 18000, 3, 2, 0, 7200, 11, 1, 0, 7200},
    {"US Mountain", "MST7MDT,M3.2.0,M11.1.0", 25200, 21600, 3, 2, 0, 7200, 11, 1, 0, 7200},
    {"US Arizona", "MST7", 25200, 25200, 0, 0, 0, 0, 0, 0, 0, 0},
    {"US Pacific", "PST8PDT,M3.2.0,M11.1.0", 28800, 25200, 3, 2, 0, 7200, 11, 1, 0, 7200},
    {"US Alaska", "AKST9AKDT,M3.2.0,M11.1.0", 32400, 28800, 3, 2, 0, 7200, 11, 1, 0, 7200},
    {"US Hawaii", "HST10", 36000, 36000, 0, 0, 0, 0, 0, 0, 0, 0},
    {"Canada Atlantic", "AST4ADT,M3.2.0,M11.1.0", 14400, 10800, 3, 2, 0, 7200, 11, 1, 0, 7200},
    {"Australia NSW, Vic, Tas, ACT", "AEST-10AEDT,M10.1.0,M4.1.0/3", -36000, -39600, 10, 1, 0, 7200, 4, 1, 0, 10800},
    {"Australia Queensland", "AEST-10", -36000, -36000, 0, 0, 0, 0, 0, 0, 0, 0},
    {"Australia South", "ACST-9:30ACDT,M10.1.0,M4.1.0/3", -34200, -37800, 10, 1, 0, 7200, 4, 1, 0, 10800},
    {"Australia Northern Territory", "ACST-9:30", -34200, -34200, 0, 0, 0, 0, 0, 0, 0, 0},
    {"Australia Western", "AWST-8", -28800, -28800, 0, 0, 0, 0, 0, 0, 0, 0},
    {"New Zealand", "NZST-12NZDT,M9.5.0,M4.1.0/3", -43200, -46800, 9, 5, 0, 7200, 4, 1, 0, 10800},
    {"South Africa", "SAST-2", -7200, -7200, 0, 0, 0, 0, 0, 0, 0, 0},
    {"India", "IST-5:30", -19800, -19800, 0, 0, 0, 0, 0, 0, 0, 0},
    {"Japan", "JST-9", -32400, -32400, 0, 0, 0, 0, 0, 0, 0, 0},
    {"UTC", "UTC0", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
};
const uint8_t NUM_TIMEZONES = sizeof(TIMEZONES) / sizeof(TIMEZONES[0]);

void WxStation::apply_timezone(const std::string &name) {
#ifdef USE_TIME_TIMEZONE
  for (const auto &z : TIMEZONES) {
    if (name != z.name)
      continue;
    time::ParsedTimezone tz{};
    tz.std_offset_seconds = z.std_off;
    tz.dst_offset_seconds = z.dst_off;
    if (z.sm != 0) {
      tz.dst_start.type = time::DSTRuleType::MONTH_WEEK_DAY;
      tz.dst_start.month = z.sm;
      tz.dst_start.week = z.sw;
      tz.dst_start.day_of_week = z.sd;
      tz.dst_start.time_seconds = z.st;
      tz.dst_end.type = time::DSTRuleType::MONTH_WEEK_DAY;
      tz.dst_end.month = z.em;
      tz.dst_end.week = z.ew;
      tz.dst_end.day_of_week = z.ed;
      tz.dst_end.time_seconds = z.et;
    }
    time::set_global_tz(tz);
    this->tz_posix_ = z.posix;
    setenv("TZ", z.posix, 1);
    tzset();
    ESP_LOGI(TAG, "Timezone: %s", z.name);
    return;
  }
  ESP_LOGW(TAG, "Unknown timezone '%s'", name.c_str());
#endif
}

// ---------------------------------------------------------------------------
static std::string url_encode(const std::string &s) {
  static const char *hex = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char) c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

static void add_param(std::string &out, const char *name, float v, int decimals) {
  if (std::isnan(v))
    return;
  char buf[48];
  snprintf(buf, sizeof(buf), "&%s=%.*f", name, decimals, v);
  out += buf;
}

void WxStation::setup() {
  this->pref_ = global_preferences->make_preference<DayRecord>(0x57A7104E);
  if (!this->pref_.load(&this->rec_))
    this->rec_ = DayRecord{};
  this->hist_pref_ = global_preferences->make_preference<RainHistory>(0x57A7104F);
  if (!this->hist_pref_.load(&this->hist_))
    this->hist_ = RainHistory{};
  if (this->in_rate_ != nullptr)
    this->in_rate_->add_on_state_callback([this](float r) {
      if (!std::isnan(r) && r > this->rec_.rate_max) {
        this->rec_.rate_max = r;
        this->rec_dirty_ = true;
      }
    });

  if (this->timezone_ != nullptr) {
    this->apply_timezone(std::string(this->timezone_->current_option().c_str()));
    this->timezone_->add_on_state_callback(
        [this](size_t) { this->apply_timezone(std::string(this->timezone_->current_option().c_str())); });
  }

  if (this->in_wind_ != nullptr)
    this->in_wind_->add_on_state_callback([this](float v) { this->on_wind_(v); });
  if (this->in_rain_ != nullptr)
    this->in_rain_->add_on_state_callback([this](float v) { this->on_rain_total_(v); });
  if (this->in_temp_ != nullptr)
    this->in_temp_->add_on_state_callback([this](float t) {
      if (std::isnan(t))
        return;
      if (std::isnan(this->rec_.temp_high) || t > this->rec_.temp_high) {
        this->rec_.temp_high = t;
        this->rec_dirty_ = true;
      }
      if (std::isnan(this->rec_.temp_low) || t < this->rec_.temp_low) {
        this->rec_.temp_low = t;
        this->rec_dirty_ = true;
      }
      if (this->dew_point_ != nullptr)
        this->dew_point_->publish_state(roundf(this->dew_point_c_() * 10) / 10);
    });
  auto gust_cb = [this](float g) {
    if (std::isnan(g))
      return;
    if (std::isnan(this->rec_.gust_max) || g > this->rec_.gust_max) {
      uint32_t day;
      uint16_t minute = 0xFFFF;
      this->local_day_(&day, &minute);
      this->rec_.gust_max = g;
      this->rec_.gust_minute = minute;
      this->rec_dirty_ = true;
      this->publish_day_();
    }
  };
  if (this->in_gust_ != nullptr)
    this->in_gust_->add_on_state_callback(gust_cb);
  if (this->in_wind_ != nullptr)
    this->in_wind_->add_on_state_callback(gust_cb);  // a reading above the last gust counts too

  this->lock_ = xSemaphoreCreateMutex();
  // Core 0, away from the radio: an HTTPS request can take a second or more
  xTaskCreatePinnedToCore(&WxStation::upload_task_, "wx_upload", 10240, this, 1, &this->task_, 0);

  this->sock_ = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (this->sock_ >= 0) {
    int yes = 1;
    lwip_setsockopt(this->sock_, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    int flags = lwip_fcntl(this->sock_, F_GETFL, 0);
    lwip_fcntl(this->sock_, F_SETFL, flags | O_NONBLOCK);
  }
  this->publish_day_();
}

void WxStation::dump_config() {
  ESP_LOGCONFIG(TAG, "Weather station");
  ESP_LOGCONFIG(TAG, "  Broadcast port: %u", this->port_);
  for (uint8_t i = 0; i < NUM_SERVICES; i++)
    ESP_LOGCONFIG(TAG, "  %s: %s", SERVICE_NAMES[i], this->has_credentials_(i) ? "on" : "off");
}

// ---------------------------------------------------------------------------
// Derived values

void WxStation::on_wind_(float mph) {
  if (std::isnan(mph))
    return;
  float dir = val_(this->in_dir_);
  WindSample &s = this->wind_[this->wind_head_];
  s.ms = millis();
  s.mph = (uint8_t) std::min(255.0f, std::max(0.0f, mph));
  s.dir = std::isnan(dir) ? 0xFFFF : (uint16_t) dir;
  this->wind_head_ = (this->wind_head_ + 1) % WIND_SLOTS;
  if (this->wind_count_ < WIND_SLOTS)
    this->wind_count_++;
  // Displays want every wind reading
  if (millis() - this->last_broadcast_ > 2000)
    this->broadcast_();
}

void WxStation::compute_wind_average_(float *avg, float *dir, uint32_t window_ms) {
  // Time-weighted: each reading counts until the next one arrives
  uint32_t now = millis();
  double sum = 0, total = 0, vx = 0, vy = 0;
  uint32_t later = now;
  for (uint16_t k = 0; k < this->wind_count_; k++) {
    const WindSample &s = this->wind_[(this->wind_head_ + WIND_SLOTS - 1 - k) % WIND_SLOTS];
    if (now - s.ms > window_ms)
      break;
    double w = (later - s.ms) / 1000.0;
    if (k == 0)
      w = std::max(w, 1.0);
    sum += s.mph * w;
    total += w;
    if (s.dir != 0xFFFF && s.mph > 0) {
      double r = s.dir * M_PI / 180.0;
      vx += s.mph * w * sin(r);
      vy += s.mph * w * cos(r);
    }
    later = s.ms;
  }
  *avg = total > 0 ? sum / total : NAN;
  if (vx == 0 && vy == 0) {
    *dir = NAN;
  } else {
    double d = atan2(vx, vy) * 180.0 / M_PI;
    *dir = d < 0 ? d + 360 : d;
  }
}

void WxStation::on_rain_total_(float mm) {
  if (std::isnan(mm))
    return;
  if (!std::isnan(this->last_rain_total_) && mm > this->last_rain_total_) {
    float d = (mm - this->last_rain_total_) * this->rain_factor_;
    this->rain_minute_[this->rain_minute_now_ % 60] += d;
    this->rec_.rain_mm += d;
    this->rec_dirty_ = true;
    this->hist_.day_mm[9] += d;
    if (!std::isnan(this->hist_.month_mm[11]))
      this->hist_.month_mm[11] += d;
    this->hist_.year_mm += d;
    if (this->time_ != nullptr && this->time_->now().is_valid())
      this->hist_.last_tip = this->time_->timestamp_now();
    this->hist_pref_.save(&this->hist_);
    this->save_record_(true);  // rain is rare and matters: save straight away
    this->publish_day_();
  }
  this->last_rain_total_ = mm;
}

float WxStation::rain_last_hour_() const {
  float t = 0;
  for (float v : this->rain_minute_)
    t += v;
  return t;
}

float WxStation::dew_point_c_() const {
  float t = val_(this->in_temp_), h = val_(this->in_hum_);
  if (std::isnan(t) || std::isnan(h) || h <= 0)
    return NAN;
  float g = logf(h / 100.0f) + 17.625f * t / (243.04f + t);
  return 243.04f * g / (17.625f - g);
}

float WxStation::sea_level_hpa_() const {
  float p = val_(this->in_pressure_);
  if (std::isnan(p))
    return NAN;
  float h = this->altitude_ != nullptr && this->altitude_->has_state() ? this->altitude_->state : 0;
  float t = val_(this->in_temp_);
  if (std::isnan(t))
    t = 15;
  return p * powf(1.0f - 0.0065f * h / (t + 0.0065f * h + 273.15f), -5.257f);
}

bool WxStation::local_day_(uint32_t *day, uint16_t *minute) {
  if (this->time_ == nullptr)
    return false;
  ESPTime now = this->time_->now();
  if (!now.is_valid())
    return false;
  *day = now.year * 10000 + now.month * 100 + now.day_of_month;
  *minute = now.hour * 60 + now.minute;
  return true;
}

void WxStation::check_day_() {
  uint32_t day;
  uint16_t minute;
  if (!this->local_day_(&day, &minute))
    return;
  if (day != this->hist_.day_key[9]) {
    ESPTime now = this->time_->now();
    this->roll_history_(day, now.year * 12 + now.month - 1, now.year);
  }
  if (day == this->rec_.day)
    return;
  if (this->rec_.day != 0)
    ESP_LOGI(TAG, "New day: resetting rain, highs and lows");
  this->rec_ = DayRecord{};
  this->rec_.day = day;
  // Start the new day from the current readings
  float t = val_(this->in_temp_);
  this->rec_.temp_high = this->rec_.temp_low = t;
  this->rec_dirty_ = true;
  this->save_record_(true);
  this->publish_day_();
}

// Moves the 10-day and 12-month rain windows on to a new day / month / year
void WxStation::roll_history_(uint32_t day, uint32_t month_key, uint16_t year) {
  RainHistory &h = this->hist_;
  if (h.day_key[9] != 0) {
    // Shift by the number of days since the last record (gaps count as unknown = 0)
    int32_t gap = 1;
    auto days = [](uint32_t k) {
      int y = k / 10000, m = (k / 100) % 100, d = k % 100;
      y -= m <= 2;
      int era = (y >= 0 ? y : y - 399) / 400;
      unsigned yoe = (unsigned) (y - era * 400);
      unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
      return (int32_t) (era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy);
    };
    gap = std::max<int32_t>(1, std::min<int32_t>(10, days(day) - days(h.day_key[9])));
    for (int i = 0; i < 10; i++) {
      int src = i + gap;
      h.day_key[i] = src < 10 ? h.day_key[src] : 0;
      h.day_mm[i] = src < 10 ? h.day_mm[src] : 0;
    }
  }
  h.day_key[9] = day;
  h.day_mm[9] = 0;
  if (h.month_key[11] != month_key) {
    int32_t gap = h.month_key[11] == 0 ? 12 : std::max<int32_t>(1, std::min<int32_t>(12, month_key - h.month_key[11]));
    for (int i = 0; i < 12; i++) {
      int src = i + gap;
      h.month_key[i] = src < 12 ? h.month_key[src] : month_key - (11 - i);
      h.month_mm[i] = src < 12 ? h.month_mm[src] : NAN;
    }
    h.month_key[11] = month_key;
    h.month_mm[11] = 0;
  }
  if (h.year != year) {
    h.year = year;
    h.year_mm = 0;
  }
  this->hist_pref_.save(&h);
  this->apply_past_rain_();  // month names now point at different slots
}

void WxStation::set_unit(uint8_t which, uint8_t index) {
  if (which >= 4)
    return;
  this->unit_[which] = index;
  if (which == 2)
    this->apply_past_rain_();  // the entry is in the rain unit
}

float WxStation::show_wind(float mph) const {
  switch (this->unit_[1]) {
    case 1: return mph * 1.609344f;
    case 2: return mph * 0.44704f;
    case 3: return mph * 0.868976f;
    default: return mph;
  }
}

const char *WxStation::wind_unit() const {
  static const char *const names[] = {"mph", "km/h", "m/s", "kn"};
  return names[this->unit_[1] < 4 ? this->unit_[1] : 0];
}

void WxStation::set_past_rain(const std::string &text) {
  this->past_rain_text_ = text;
  this->apply_past_rain_();
}

// "Jan 72, Feb 55.5" -> extra_mm_[] for the most recent of each named month
// (this month included)
void WxStation::apply_past_rain_() {
  for (float &x : this->extra_mm_)
    x = 0;
  uint32_t now_key = this->hist_.month_key[11];
  if (now_key == 0)
    return;  // no date yet; done again when the month is known
  static const char *const names[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                      "jul", "aug", "sep", "oct", "nov", "dec"};
  const std::string &t = this->past_rain_text_;
  size_t i = 0;
  while (i < t.size()) {
    if (!isalpha((unsigned char) t[i])) {
      i++;
      continue;
    }
    size_t w = i;
    while (i < t.size() && isalpha((unsigned char) t[i]))
      i++;
    if (i - w < 3)
      continue;
    char m3[4] = {(char) tolower(t[w]), (char) tolower(t[w + 1]), (char) tolower(t[w + 2]), 0};
    int month = -1;
    for (int k = 0; k < 12; k++)
      if (strcmp(m3, names[k]) == 0)
        month = k;
    if (month < 0)
      continue;
    // The amount: the next number after the month name
    while (i < t.size() && !isdigit((unsigned char) t[i]) && t[i] != '.' && !isalpha((unsigned char) t[i]))
      i++;
    if (i >= t.size() || isalpha((unsigned char) t[i]))
      continue;
    char *end;
    float v = strtof(t.c_str() + i, &end);
    i = end - t.c_str();
    if (!(v >= 0) || v > 5000)
      continue;
    if (this->unit_[2] == 1)
      v *= 25.4f;
    int back = ((int) (now_key % 12) - month + 12) % 12;  // months before this one
    this->extra_mm_[11 - back] = v;
  }
}

float WxStation::month_total_(int i) const {
  float own = this->hist_.month_mm[i], extra = this->extra_mm_[i];
  if (std::isnan(own))
    return extra > 0 ? extra : NAN;
  return own + extra;
}

float WxStation::year_total_() const {
  float t = this->hist_.year_mm;
  uint32_t now_key = this->hist_.month_key[11];
  for (int i = 0; i < 12; i++)
    if (now_key != 0 && now_key - (11 - i) >= now_key - now_key % 12)  // same calendar year
      t += this->extra_mm_[i];
  return t;
}

// Local time minus UTC, in seconds (includes summer time)
int32_t WxStation::utc_offset_() const {
  ESPTime l = this->time_->now(), u = this->time_->utcnow();
  int32_t ls = l.hour * 3600 + l.minute * 60 + l.second, us = u.hour * 3600 + u.minute * 60 + u.second;
  int32_t dd = l.day_of_year - u.day_of_year;
  if (dd > 1)
    dd = -1;  // year boundary
  else if (dd < -1)
    dd = 1;
  return dd * 86400 + ls - us;
}

float WxStation::pressure_change_() const {
  if (this->press_count_ < 37)
    return NAN;
  float now = this->press_[(this->press_head_ + 36) % 37], then = this->press_[this->press_head_];
  return std::isnan(now) || std::isnan(then) ? NAN : now - then;
}

void WxStation::save_record_(bool now) {
  if (!this->rec_dirty_)
    return;
  if (!now && millis() - this->rec_saved_ms_ < 300000)
    return;  // spare the flash: highs and lows are saved every 5 minutes at most
  this->pref_.save(&this->rec_);
  this->rec_dirty_ = false;
  this->rec_saved_ms_ = millis();
}

void WxStation::publish_day_() {
  if (this->rain_today_ != nullptr)
    this->rain_today_->publish_state(roundf(this->rec_.rain_mm * 10) / 10);
  if (this->temp_high_ != nullptr && !std::isnan(this->rec_.temp_high))
    this->temp_high_->publish_state(this->rec_.temp_high);
  if (this->temp_low_ != nullptr && !std::isnan(this->rec_.temp_low))
    this->temp_low_->publish_state(this->rec_.temp_low);
  if (this->gust_max_ != nullptr && !std::isnan(this->rec_.gust_max))
    this->gust_max_->publish_state(this->rec_.gust_max);
  if (this->gust_max_time_ != nullptr) {
    char buf[8] = "";
    if (this->rec_.gust_minute < 1440)
      snprintf(buf, sizeof(buf), "%02u:%02u", this->rec_.gust_minute / 60, this->rec_.gust_minute % 60);
    this->gust_max_time_->publish_state(buf);
  }
}

void WxStation::loop() {
  uint32_t now = millis();

  // Roll the per-minute rain buckets
  uint32_t m = now / 60000;
  while (this->rain_minute_now_ < m) {
    this->rain_minute_now_++;
    this->rain_minute_[this->rain_minute_now_ % 60] = 0;
  }

  if (now - this->last_day_check_ > 10000) {
    this->last_day_check_ = now;
    this->check_day_();
    this->save_record_(false);
    float avg, dir;
    this->compute_wind_average_(&avg, &dir);
    if (this->wind_avg_ != nullptr && !std::isnan(avg))
      this->wind_avg_->publish_state(roundf(avg * 10) / 10);
    if (this->dir_avg_ != nullptr && !std::isnan(dir))
      this->dir_avg_->publish_state(roundf(dir));
    if (this->rain_hour_ != nullptr)
      this->rain_hour_->publish_state(roundf(this->rain_last_hour_() * 10) / 10);
    if (this->pressure_sl_ != nullptr) {
      float p = this->sea_level_hpa_();
      if (!std::isnan(p))
        this->pressure_sl_->publish_state(roundf(p * 10) / 10);
    }
  }

  // Sea-level pressure every 5 minutes, for the 3-hour tendency
  if (this->in_pressure_ != nullptr && (this->press_last_ == 0 || now - this->press_last_ >= 300000)) {
    float p = this->sea_level_hpa_();
    if (!std::isnan(p)) {
      this->press_last_ = now;
      this->press_[this->press_head_] = p;
      this->press_head_ = (this->press_head_ + 1) % 37;
      if (this->press_count_ < 37)
        this->press_count_++;
    }
  }

  // Keep displays fed even in a flat calm (no new wind readings)
  if (now - this->last_broadcast_ > 10000)
    this->broadcast_();

  this->queue_uploads_();

  if (now - this->last_status_ > 15000) {
    this->last_status_ = now;
    this->publish_status_();
  }
}

// ---------------------------------------------------------------------------
// Broadcast for displays: one JSON line per packet to UDP port 45120

// Locked: displays get the reason and where to fix it, but no weather
void WxStation::add_update_fields_(std::string &j) const {
  char b[48];
  snprintf(b, sizeof(b), ",\"auto_update\":%d,\"update_req\":%u", this->auto_update_ ? 1 : 0,
           (unsigned) this->update_req_);
  j += b;
}

void WxStation::broadcast_locked_() {
  std::string j = "{\"v\":1,\"name\":\"";
  j += App.get_name();
  j += "\",\"locked\":1";
#ifdef USE_SP_LICENCE
  j += ",\"lock_reason\":\"";
  j += this->licence_->lock_reason();
  j += "\",\"renew\":\"";
  j += this->licence_->renew_url();
  j += "\"";
#endif
  auto ips = network::get_ip_addresses();
  for (auto &ip : ips) {
    if (ip.is_ip4() && ip.is_set()) {
      char addr[network::IP_ADDRESS_BUFFER_SIZE], buf[72];
      snprintf(buf, sizeof(buf), ",\"setup\":\"http://%s\"", ip.str_to(addr));
      j += buf;
      break;
    }
  }
  if (this->time_ != nullptr && this->time_->now().is_valid()) {
    char buf[32];
    snprintf(buf, sizeof(buf), ",\"t\":%u", (unsigned) this->time_->timestamp_now());
    j += buf;
  }
  this->add_update_fields_(j);
  j += "}";
  struct sockaddr_in to {};
  to.sin_family = AF_INET;
  to.sin_port = htons(this->port_);
  to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
  lwip_sendto(this->sock_, j.data(), j.size(), 0, (struct sockaddr *) &to, sizeof(to));
}

void WxStation::broadcast_() {
  this->last_broadcast_ = millis();
  if (this->sock_ < 0)
    return;
  if (this->locked()) {
    this->broadcast_locked_();
    return;
  }
  float avg, dir;
  this->compute_wind_average_(&avg, &dir);
  std::string j = "{\"v\":1,\"name\":\"";
  j += App.get_name();
  j += "\"";
  auto add = [&j](const char *k, float v, int dec) {
    if (std::isnan(v))
      return;
    char buf[40];
    snprintf(buf, sizeof(buf), ",\"%s\":%.*f", k, dec, v);
    j += buf;
  };
  if (this->time_ != nullptr && this->time_->now().is_valid())
    add("t", (float) this->time_->timestamp_now(), 0);
  add("temp", val_(this->in_temp_), 1);
  add("hum", val_(this->in_hum_), 0);
  add("dew", this->dew_point_c_(), 1);
  add("wind", val_(this->in_wind_), 0);
  add("dir", val_(this->in_dir_), 0);
  add("gust", val_(this->in_gust_), 0);
  add("wind_avg", avg, 1);
  {
    float a1, d1;
    this->compute_wind_average_(&a1, &d1, 60000);
    add("wind_avg1", a1, 1);
  }
  add("dir_avg", dir, 0);
  add("rain_rate", val_(this->in_rate_), 1);
  add("rain_day", this->rec_.rain_mm, 1);
  add("rain_hour", this->rain_last_hour_(), 1);
  add("pressure", this->sea_level_hpa_(), 1);
  add("solar", val_(this->in_solar_), 0);
  add("uv", val_(this->in_uv_), 1);
  add("temp_high", this->rec_.temp_high, 1);
  add("temp_low", this->rec_.temp_low, 1);
  add("gust_max", this->rec_.gust_max, 0);
  add("rate_max", this->rec_.rate_max, 1);
  add("rain_month", this->month_total_(11), 1);
  add("rain_year", this->year_total_(), 1);
  add("pressure_change", this->pressure_change_(), 1);
  {
    // Reception %: with the transmitter left on "Any" there's no figure, so
    // report whether readings are still arriving
    bool fresh = this->wind_count_ > 0 &&
                 millis() - this->wind_[(this->wind_head_ + WIND_SLOTS - 1) % WIND_SLOTS].ms < 60000;
    float rx = val_(this->in_rx_), rxw = val_(this->in_rx_wind_);
    if (std::isnan(rx))
      rx = fresh ? 100 : 0;
    if (std::isnan(rxw))
      rxw = fresh ? 100 : 0;
    add("rx", rx, 0);
    add("rx_wind", rxw, 0);
  }
  if (this->hist_.last_tip != 0)
    add("last_rain", (float) this->hist_.last_tip, 0);
  if (this->lat_ != nullptr && this->lon_ != nullptr && this->lat_->has_state() && this->lon_->has_state() &&
      (this->lat_->state != 0 || this->lon_->state != 0)) {
    add("lat", this->lat_->state, 3);
    add("lon", this->lon_->state, 3);
  }
  if (this->time_ != nullptr && this->time_->now().is_valid()) {
    add("utc_offset", (float) this->utc_offset_(), 0);
    j += ",\"tz\":\"";
    j += this->tz_posix_;
    j += "\"";
  }
  {
    // Units the displays should show
    static const char *const t[] = {"C", "F"}, *const w[] = {"mph", "kmh", "ms", "kn"}, *const r[] = {"mm", "in"},
                             *const p[] = {"hPa", "inHg"};
    char b[48];
    snprintf(b, sizeof(b), ",\"units\":\"%s,%s,%s,%s\"", t[this->unit_[0] % 2], w[this->unit_[1] % 4],
             r[this->unit_[2] % 2], p[this->unit_[3] % 2]);
    j += b;
  }
  // Charts: rain per day (oldest first, today last) and per month (NaN = no record)
  {
    j += ",\"rain_days\":\"";
    for (int i = 0; i < 10; i++) {
      char b[16];
      snprintf(b, sizeof(b), "%s%.1f", i ? ";" : "", this->hist_.day_mm[i]);
      j += b;
    }
    j += "\",\"rain_months\":\"";
    for (int i = 0; i < 12; i++) {
      char b[16];
      float m = this->month_total_(i);
      if (std::isnan(m))
        snprintf(b, sizeof(b), "%s", i ? ";" : "");
      else
        snprintf(b, sizeof(b), "%s%.1f", i ? ";" : "", m);
      j += b;
    }
    j += "\"";
  }
  if (this->rec_.gust_minute < 1440) {
    char buf[32];
    snprintf(buf, sizeof(buf), ",\"gust_max_at\":\"%02u:%02u\"", this->rec_.gust_minute / 60,
             this->rec_.gust_minute % 60);
    j += buf;
  }
  if (this->radio_ != nullptr) {
    add("rssi", this->radio_->station_rssi(this->radio_->iss_id() ? this->radio_->iss_id() : 1), 0);
    if (this->radio_->station_battery_low(this->radio_->iss_id()) ||
        this->radio_->station_battery_low(this->radio_->wind_id()))
      j += ",\"battery_low\":true";
  }
  this->add_update_fields_(j);
  j += "}";

  struct sockaddr_in to {};
  to.sin_family = AF_INET;
  to.sin_port = htons(this->port_);
  to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
  lwip_sendto(this->sock_, j.data(), j.size(), 0, (struct sockaddr *) &to, sizeof(to));
}

// ---------------------------------------------------------------------------
// Uploads

bool WxStation::has_credentials_(uint8_t svc) const {
  return this->cred_id_[svc] != nullptr && this->cred_key_[svc] != nullptr && !this->cred_id_[svc]->state.empty() &&
         !this->cred_key_[svc]->state.empty();
}

// Weather Underground-style parameters (imperial), shared by WU, WOW and PWSWeather
std::string WxStation::common_params_(bool) const {
  std::string p;
  float t = val_(this->in_temp_), dp = this->dew_point_c_();
  add_param(p, "tempf", std::isnan(t) ? NAN : t * 9 / 5 + 32, 1);
  add_param(p, "humidity", val_(this->in_hum_), 0);
  add_param(p, "dewptf", std::isnan(dp) ? NAN : dp * 9 / 5 + 32, 1);
  add_param(p, "windspeedmph", val_(this->in_wind_), 1);
  add_param(p, "windgustmph", val_(this->in_gust_), 1);
  add_param(p, "winddir", val_(this->in_dir_), 0);
  add_param(p, "rainin", this->rain_last_hour_() / 25.4f, 3);
  add_param(p, "dailyrainin", this->rec_.rain_mm / 25.4f, 3);
  float sl = this->sea_level_hpa_();
  add_param(p, "baromin", std::isnan(sl) ? NAN : sl / 33.8639f, 3);
  add_param(p, "solarradiation", val_(this->in_solar_), 0);
  add_param(p, "UV", val_(this->in_uv_), 1);
  return p;
}

void WxStation::queue_uploads_() {
  if (this->locked())
    return;  // no subscription
  if (std::isnan(val_(this->in_temp_)) && std::isnan(val_(this->in_wind_)))
    return;  // nothing received yet
  uint32_t now = millis();
  ESPTime utc = this->time_ != nullptr ? this->time_->utcnow() : ESPTime{};
  bool have_time = this->time_ != nullptr && this->time_->now().is_valid();

  for (uint8_t svc = 0; svc < NUM_SERVICES; svc++) {
    if (!this->has_credentials_(svc) || this->busy_[svc])
      continue;
    if (this->last_sent_[svc] != 0 && now - this->last_sent_[svc] < INTERVAL_S[svc] * 1000)
      continue;
    if (svc != SVC_WU && !have_time)
      continue;  // these need the real time in the request
    std::string id = url_encode(this->cred_id_[svc]->state), key = url_encode(this->cred_key_[svc]->state);
    char date[40];
    std::string url;
    switch (svc) {
      case SVC_WU:
        url = "https://rtupdate.wunderground.com/weatherstation/updateweatherstation.php?ID=" + id + "&PASSWORD=" +
              key + "&dateutc=now&action=updateraw&realtime=1&rtfreq=5&softwaretype=" + SOFTWARE +
              this->common_params_(false);
        break;
      case SVC_WOW:
      case SVC_PWS:
        snprintf(date, sizeof(date), "%04u-%02u-%02u+%02u%%3A%02u%%3A%02u", utc.year, utc.month, utc.day_of_month,
                 utc.hour, utc.minute, utc.second);
        if (svc == SVC_WOW)
          url = "https://wow.metoffice.gov.uk/automaticreading?siteid=" + id + "&siteAuthenticationKey=" + key;
        else
          url = "https://pwsupdate.pwsweather.com/api/v1/submitwx?ID=" + id + "&PASSWORD=" + key;
        url += std::string("&dateutc=") + date + "&softwaretype=" + SOFTWARE + this->common_params_(false);
        break;
      case SVC_WC: {
        // Weathercloud: metric integers in tenths (72 = 7.2 °C, 45 = 4.5 m/s)
        float avg, dir;
        this->compute_wind_average_(&avg, &dir);
        snprintf(date, sizeof(date), "&date=%04u%02u%02u&time=%02u%02u", utc.year, utc.month, utc.day_of_month,
                 utc.hour, utc.minute);
        url = "https://api.weathercloud.net/v01/set?wid=" + id + "&key=" + key + date + "&software=" + SOFTWARE;
        const float MS10 = 0.44704f * 10;
        add_param(url, "temp", val_(this->in_temp_) * 10, 0);
        add_param(url, "hum", val_(this->in_hum_), 0);
        add_param(url, "dew", this->dew_point_c_() * 10, 0);
        add_param(url, "wspd", val_(this->in_wind_) * MS10, 0);
        add_param(url, "wspdavg", avg * MS10, 0);
        add_param(url, "wspdhi", val_(this->in_gust_) * MS10, 0);
        add_param(url, "wdir", val_(this->in_dir_), 0);
        add_param(url, "wdiravg", dir, 0);
        add_param(url, "rain", this->rec_.rain_mm * 10, 0);
        add_param(url, "rainrate", val_(this->in_rate_) * 10, 0);
        add_param(url, "bar", this->sea_level_hpa_() * 10, 0);
        add_param(url, "solarrad", val_(this->in_solar_) * 10, 0);
        add_param(url, "uvi", val_(this->in_uv_) * 10, 0);
        break;
      }
      default:
        continue;
    }
    this->last_sent_[svc] = now;
    this->busy_[svc] = true;
    xSemaphoreTake(this->lock_, portMAX_DELAY);
    this->jobs_.push_back(Job{svc, std::move(url)});
    xSemaphoreGive(this->lock_);
    xTaskNotifyGive(this->task_);
  }
}

void WxStation::upload_task_(void *arg) {
  auto *self = static_cast<WxStation *>(arg);
  while (true) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    while (true) {
      Job job;
      xSemaphoreTake(self->lock_, portMAX_DELAY);
      bool have = !self->jobs_.empty();
      if (have) {
        job = std::move(self->jobs_.front());
        self->jobs_.pop_front();
      }
      xSemaphoreGive(self->lock_);
      if (!have)
        break;
      self->run_job_(job);
    }
  }
}

void WxStation::run_job_(const Job &job) {
  // One connection per service, kept open: WU gets a request every few seconds and a
  // fresh TLS handshake each time would be slow.
  static esp_http_client_handle_t clients[NUM_SERVICES] = {};
  esp_http_client_handle_t &c = clients[job.svc];
  if (c == nullptr) {
    esp_http_client_config_t cfg{};
    cfg.url = job.url.c_str();
    cfg.timeout_ms = 10000;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.keep_alive_enable = true;
    cfg.buffer_size = 1024;
    cfg.buffer_size_tx = 1536;
    c = esp_http_client_init(&cfg);
  } else {
    esp_http_client_set_url(c, job.url.c_str());
  }
  int status = -1;
  if (c != nullptr && esp_http_client_perform(c) == ESP_OK) {
    status = esp_http_client_get_status_code(c);
  } else if (c != nullptr) {
    esp_http_client_cleanup(c);  // start afresh next time
    c = nullptr;
  }
  uint32_t day;
  uint16_t minute = 0;
  if (!this->local_day_(&day, &minute))
    minute = 0;
  this->result_[job.svc] = status;
  this->result_at_[job.svc] = minute + 1;
  this->busy_[job.svc] = false;
  if (status != 200)
    ESP_LOGW(TAG, "%s upload failed (%d)", SERVICE_NAMES[job.svc], status);
}

void WxStation::publish_status_() {
  if (this->upload_status_ == nullptr)
    return;
  std::string s;
  for (uint8_t i = 0; i < NUM_SERVICES; i++) {
    if (!this->has_credentials_(i))
      continue;
    if (!s.empty())
      s += "; ";
    s += SERVICE_NAMES[i];
    int r = this->result_[i];
    uint32_t at = this->result_at_[i];
    char buf[40];
    if (r == 0)
      snprintf(buf, sizeof(buf), " waiting");
    else if (r == 200)
      snprintf(buf, sizeof(buf), " OK %02u:%02u", (unsigned) ((at - 1) / 60), (unsigned) ((at - 1) % 60));
    else if (r < 0)
      snprintf(buf, sizeof(buf), " can't connect");
    else if (r == 401 || r == 403)
      snprintf(buf, sizeof(buf), " wrong ID or key (%d)", r);
    else
      snprintf(buf, sizeof(buf), " error %d", r);
    s += buf;
  }
  if (s.empty())
    s = "No uploads set up";
  if (this->locked())
    s = "Paused: SkyPulse subscription needed";
  if (s != this->status_text_) {
    this->status_text_ = s;
    this->upload_status_->publish_state(s);
  }
}

}  // namespace wx_station
}  // namespace esphome
