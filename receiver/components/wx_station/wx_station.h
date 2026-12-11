#pragma once

// Weather station logic that runs on the receiver itself, with no Home Assistant:
//  - derived values: dew point, 10-minute average wind, rain today / last hour,
//    today's highs and lows, sea-level pressure
//  - uploads to Weather Underground, Weathercloud and PWSWeather (WOW support kept in code but
//    not wired up: the Met Office retires WOW in 2026)
//    (on a separate task, so the radio never misses a packet)
//  - a UDP broadcast of every reading for displays on the same network

#include <atomic>
#include <deque>
#include <string>

#include "esphome/core/component.h"
#include "esphome/core/preferences.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/text/text.h"
#include "esphome/components/select/select.h"
#include "esphome/components/number/number.h"
#include "esphome/components/time/real_time_clock.h"
#include "../davis_iss/davis_iss.h"
#ifdef USE_SP_LICENCE
#include "../sp_licence/sp_licence.h"
#endif

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace esphome {
namespace wx_station {

enum Service : uint8_t { SVC_WU = 0, SVC_WC, SVC_WOW, SVC_PWS, NUM_SERVICES };

// Saved across restarts so a power cut doesn't lose today's figures
struct DayRecord {
  uint32_t day{0};        // local date as YYYYMMDD
  float rain_mm{0};
  float temp_high{NAN};
  float temp_low{NAN};
  float gust_max{NAN};    // mph
  uint16_t gust_minute{0xFFFF};  // local minute of day the max was reached
  float rate_max{0};      // mm/h
} __attribute__((packed));

// Rain history for the display's charts, also kept across restarts
struct RainHistory {
  uint32_t day_key[10]{};   // YYYYMMDD, oldest first; [9] = today
  float day_mm[10]{};
  uint32_t month_key[12]{};  // year * 12 + month - 1, oldest first; [11] = this month
  float month_mm[12];       // NAN = receiver wasn't running then
  uint16_t year{0};
  float year_mm{0};
  uint32_t last_tip{0};     // UTC epoch of the last bucket tip
  RainHistory() {
    for (int i = 0; i < 12; i++)
      month_mm[i] = NAN;
  }
} __attribute__((packed));

class WxStation : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::LATE; }

  // Inputs
  void set_time(time::RealTimeClock *t) { this->time_ = t; }
  void set_radio(davis_iss::DavisISSComponent *r) { this->radio_ = r; }
  void set_wind_speed(sensor::Sensor *s) { this->in_wind_ = s; }
  void set_wind_direction(sensor::Sensor *s) { this->in_dir_ = s; }
  void set_wind_gust(sensor::Sensor *s) { this->in_gust_ = s; }
  void set_temperature(sensor::Sensor *s) { this->in_temp_ = s; }
  void set_humidity(sensor::Sensor *s) { this->in_hum_ = s; }
  void set_rain_total(sensor::Sensor *s) { this->in_rain_ = s; }
  void set_rain_rate(sensor::Sensor *s) { this->in_rate_ = s; }
  void set_solar(sensor::Sensor *s) { this->in_solar_ = s; }
  void set_uv(sensor::Sensor *s) { this->in_uv_ = s; }
  void set_pressure(sensor::Sensor *s) { this->in_pressure_ = s; }
  void set_reception(sensor::Sensor *iss, sensor::Sensor *wind) {
    this->in_rx_ = iss;
    this->in_rx_wind_ = wind;
  }

  // Settings (entities on the settings page)
  void set_altitude(number::Number *n) { this->altitude_ = n; }
  void set_location(number::Number *lat, number::Number *lon) {
    this->lat_ = lat;
    this->lon_ = lon;
  }
  void set_timezone(select::Select *s) { this->timezone_ = s; }
  void set_credentials(uint8_t svc, text::Text *id, text::Text *key) {
    this->cred_id_[svc] = id;
    this->cred_key_[svc] = key;
  }
  void set_broadcast_port(uint16_t port) { this->port_ = port; }
#ifdef USE_SP_LICENCE
  void set_licence(sp_licence::Licence *l) { this->licence_ = l; }
#endif
  // No subscription: no uploads, and displays are told to show the lock screen
  bool locked() const {
#ifdef USE_SP_LICENCE
    return this->licence_ != nullptr && this->licence_->locked();
#else
    return false;
#endif
  }

  // Outputs
  void set_dew_point_sensor(sensor::Sensor *s) { this->dew_point_ = s; }
  void set_wind_average_sensor(sensor::Sensor *s) { this->wind_avg_ = s; }
  void set_wind_direction_average_sensor(sensor::Sensor *s) { this->dir_avg_ = s; }
  void set_rain_today_sensor(sensor::Sensor *s) { this->rain_today_ = s; }
  void set_rain_hour_sensor(sensor::Sensor *s) { this->rain_hour_ = s; }
  void set_temp_high_sensor(sensor::Sensor *s) { this->temp_high_ = s; }
  void set_temp_low_sensor(sensor::Sensor *s) { this->temp_low_ = s; }
  void set_gust_max_sensor(sensor::Sensor *s) { this->gust_max_ = s; }
  void set_sea_level_pressure_sensor(sensor::Sensor *s) { this->pressure_sl_ = s; }
  void set_gust_max_time_sensor(text_sensor::TextSensor *s) { this->gust_max_time_ = s; }
  void set_upload_status_sensor(text_sensor::TextSensor *s) { this->upload_status_ = s; }

  // Apply a timezone by its option name (see TIMEZONES in wx_station.cpp)
  void apply_timezone(const std::string &name);

  // Units picked on the settings page. Everything is stored and uploaded in
  // metric (wind in mph); displays convert when they show it.
  // which: 0 temperature (C, F), 1 wind (mph, km/h, m/s, knots),
  //        2 rain (mm, in), 3 pressure (hPa, inHg)
  void set_unit(uint8_t which, uint8_t index);
  uint8_t unit(uint8_t which) const { return which < 4 ? this->unit_[which] : 0; }
  float show_temp(float c) const { return this->unit_[0] == 1 ? c * 1.8f + 32.0f : c; }
  float show_wind(float mph) const;
  const char *wind_unit() const;
  // Rain calibration: new rain is multiplied by this (1 = as measured)
  // Automatic updates (followed by displays) and "install now" requests
  void set_auto_update(bool on) { this->auto_update_ = on; }
  void request_update() { this->update_req_++; }
  void set_rain_factor(float f) { this->rain_factor_ = (std::isnan(f) || f <= 0) ? 1.0f : f; }
  // Rain measured before SkyPulse, as month totals: "Jan 72, Feb 55.5" (in
  // the chosen rain unit). Added to SkyPulse's own counts; replaces any
  // earlier entry rather than adding to it.
  void set_past_rain(const std::string &text);
  float past_rain_mm(int i) const { return i >= 0 && i < 12 ? this->extra_mm_[i] : 0; }

 protected:
  struct WindSample {
    uint32_t ms;
    uint8_t mph;
    uint16_t dir;
  };
  struct Job {
    uint8_t svc;
    std::string url;
  };

  static void upload_task_(void *arg);
  void run_job_(const Job &job);

  void on_wind_(float mph);
  void on_rain_total_(float mm);
  void check_day_();
  bool local_day_(uint32_t *day, uint16_t *minute);
  void save_record_(bool now);
  void publish_day_();
  void compute_wind_average_(float *avg, float *dir, uint32_t window_ms = 600000);
  void roll_history_(uint32_t day, uint32_t month_key, uint16_t year);
  int32_t utc_offset_() const;
  float pressure_change_() const;
  float rain_last_hour_() const;
  float dew_point_c_() const;
  void apply_past_rain_();
  float month_total_(int i) const;  // SkyPulse's count + rain before SkyPulse, NAN if neither
  float year_total_() const;
  float sea_level_hpa_() const;
  void queue_uploads_();
  void broadcast_();
  void publish_status_();
  bool has_credentials_(uint8_t svc) const;
  std::string common_params_(bool metric_tenths) const;

  static float val_(sensor::Sensor *s) { return s != nullptr && s->has_state() ? s->state : NAN; }

  time::RealTimeClock *time_{nullptr};
  davis_iss::DavisISSComponent *radio_{nullptr};
  sensor::Sensor *in_wind_{nullptr}, *in_dir_{nullptr}, *in_gust_{nullptr}, *in_temp_{nullptr}, *in_hum_{nullptr},
      *in_rain_{nullptr}, *in_rate_{nullptr}, *in_solar_{nullptr}, *in_uv_{nullptr}, *in_pressure_{nullptr},
      *in_rx_{nullptr}, *in_rx_wind_{nullptr};
  number::Number *lat_{nullptr}, *lon_{nullptr};
  const char *tz_posix_{"UTC0"};
  number::Number *altitude_{nullptr};
  select::Select *timezone_{nullptr};
  text::Text *cred_id_[NUM_SERVICES]{};
  text::Text *cred_key_[NUM_SERVICES]{};
  uint16_t port_{45120};

  sensor::Sensor *dew_point_{nullptr}, *wind_avg_{nullptr}, *dir_avg_{nullptr}, *rain_today_{nullptr},
      *rain_hour_{nullptr}, *temp_high_{nullptr}, *temp_low_{nullptr}, *gust_max_{nullptr}, *pressure_sl_{nullptr};
  text_sensor::TextSensor *gust_max_time_{nullptr}, *upload_status_{nullptr};

  // 10-minute wind history (a reading every ~2.5 s)
  static const uint16_t WIND_SLOTS = 300;
  WindSample wind_[WIND_SLOTS];
  uint16_t wind_head_{0};
  uint16_t wind_count_{0};

  // Rain in each of the last 60 minutes
  float rain_minute_[60]{};
  uint32_t rain_minute_now_{0};  // millis() / 60000 of the current bucket
  float last_rain_total_{NAN};

  DayRecord rec_;
  ESPPreferenceObject pref_;
  RainHistory hist_;
  ESPPreferenceObject hist_pref_;
  // Sea-level pressure every 5 minutes for the 3-hour tendency
  float press_[37];
  uint8_t press_head_{0}, press_count_{0};
  uint32_t press_last_{0};
  bool rec_dirty_{false};
  uint32_t rec_saved_ms_{0};
  uint32_t last_day_check_{0};

  // Uploads
  std::deque<Job> jobs_;
  SemaphoreHandle_t lock_{nullptr};
  TaskHandle_t task_{nullptr};
#ifdef USE_SP_LICENCE
  sp_licence::Licence *licence_{nullptr};
#endif
  void broadcast_locked_();
  std::atomic<bool> busy_[NUM_SERVICES]{};
  std::atomic<int> result_[NUM_SERVICES]{};      // HTTP status, or -1 = connection failed, 0 = never
  std::atomic<uint32_t> result_at_[NUM_SERVICES]{};  // local minute of day + 1 of the last result
  uint32_t last_sent_[NUM_SERVICES]{};
  uint32_t last_status_{0};
  std::string status_text_;

  // Units, rain calibration and rain before SkyPulse
  uint8_t unit_[4]{};
  bool auto_update_{true};
  uint32_t update_req_{0};
  void add_update_fields_(std::string &j) const;
  float rain_factor_{1.0f};
  std::string past_rain_text_;
  float extra_mm_[12]{};  // lines up with hist_.month_*[]

  // Broadcast
  int sock_{-1};
  uint32_t last_broadcast_{0};
};

extern const uint8_t NUM_TIMEZONES;

}  // namespace wx_station
}  // namespace esphome
