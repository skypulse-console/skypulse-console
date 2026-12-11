#pragma once

// Listens for the Weather Console receiver's broadcast (one JSON object per UDP
// packet, port 45120) and feeds it into ESPHome sensors, so a display needs no
// Home Assistant and no setup beyond joining the same Wi-Fi.
//
// Also works out what the receiver can't send:
//  - sun elevation, sunrise and sunset (from the station's latitude/longitude)
//  - 24 hours of history for the charts, kept in memory

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "esphome/core/component.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"

namespace esphome {
namespace wx_feed {

// One hour (or six-hour block) of the MET Norway forecast
struct FcPoint {
  uint32_t t;            // UTC epoch, start of the period
  float temp;            // air temperature at t
  float rain1, rain6;    // precipitation next 1 h / next 6 h (NAN = not given)
  float press;           // modelled sea-level pressure at t, hPa (NAN = not given)
  char sym1[28], sym6[28];  // symbol codes, e.g. "partlycloudy_day"
};

struct HistPoint {
  uint32_t t;  // UTC epoch seconds
  float v;
};

class WxFeed : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void set_port(uint16_t port) { this->port_ = port; }
  // Turns on the MET Norway forecast. MET asks every app to identify itself
  // with a name and a contact (website or e-mail) in the User-Agent.
  void set_forecast_user_agent(const std::string &ua) { this->fc_agent_ = ua; }
  void add_sensor(const std::string &key, sensor::Sensor *s) { this->sensors_[key].push_back(s); }
  void add_text_sensor(const std::string &key, text_sensor::TextSensor *s) { this->texts_[key].push_back(s); }

  // A packet arrived in the last 30 seconds
  bool connected() const { return this->last_rx_ != 0 && millis() - this->last_rx_ < 30000; }
  // Milliseconds since the last packet (UINT32_MAX = never)
  uint32_t silence_ms() const { return this->last_rx_ == 0 ? UINT32_MAX : millis() - this->last_rx_; }
  const std::string &receiver_name() const { return this->name_; }

  // Latest value of any number / text field (NAN / "" if not sent)
  float value(const std::string &key) const;
  std::string text(const std::string &key) const;

  // Minute-by-minute history (last 24 h) for: temp, hum, wind_avg1, gust, rain_rate, rain_day, pressure
  const std::vector<HistPoint> &history(const std::string &key) const;

 protected:
  void handle_packet_(const char *data, size_t len);
  void publish_(const std::string &key, float v);
  void publish_text_(const std::string &key, const std::string &v);
  void update_sun_();
  void record_history_();
  void update_forecast_outputs_();
  static void forecast_task_(void *arg);
  bool fetch_forecast_(float lat, float lon);

  uint16_t port_{45120};
  int sock_{-1};
  uint32_t last_rx_{0};
  std::string name_;  // the receiver this display follows (the first one heard)

  std::map<std::string, std::vector<sensor::Sensor *>> sensors_;
  std::map<std::string, std::vector<text_sensor::TextSensor *>> texts_;
  std::map<std::string, float> values_;
  std::map<std::string, std::string> strings_;
  std::map<std::string, std::vector<HistPoint>> history_;

  int32_t utc_offset_{INT32_MIN};
  std::string tz_;
  uint32_t last_sun_{0};
  uint32_t last_minute_{0};

  // Forecast: fetched on its own task, turned into display text in loop()
  std::string fc_agent_;
  std::atomic<float> fc_lat_{NAN}, fc_lon_{NAN};
  std::atomic<bool> fc_new_{false};
  std::mutex fc_mutex_;
  std::vector<FcPoint> fc_points_;  // guarded by fc_mutex_
  uint32_t fc_fetched_{0};          // UTC epoch of the last good fetch (guarded)
  std::string fc_last_modified_;    // task only
  uint32_t last_fc_out_{0};
  uint32_t last_rx_press_{0};  // millis() of the last pressure reading from the receiver
  void update_model_pressure_(const std::vector<FcPoint> &pts, uint32_t fetched, uint32_t now);
};

}  // namespace wx_feed
}  // namespace esphome
