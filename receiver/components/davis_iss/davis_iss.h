#pragma once

// Receives Davis Vantage Pro2 transmitters (ISS, anemometer transmitter kit) directly
// with an SX1276 in FSK mode, following each transmitter's frequency hopping.
// Protocol details from kobuki/VPTools and dekay/DavisRFM69.
// Works in every Davis region; with region "auto" it searches the bands the
// board's antenna suits (868 MHz or 915 MHz versions) and remembers the result.

#include "esphome/core/component.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"
#include <cmath>
#include "esphome/components/spi/spi.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"

namespace esphome {
namespace davis_iss {

static const uint8_t MAX_STATIONS = 8;
static const uint8_t PACKET_LEN = 10;

struct Station {
  bool tracked{false};
  uint8_t channel{0};       // channel index of the next expected packet
  uint32_t next_rx{0};      // micros() when the next packet should be ready
  uint32_t interval{0};     // transmit interval in micros
  uint32_t last_seen{0};    // millis() of the last good packet
  uint16_t misses{0};       // consecutive missed packets
  uint32_t received{0};
  uint32_t missed{0};
  bool battery_low{false};
  float rssi{NAN};          // last good packet
  uint8_t kinds{0};         // KIND_* bits seen from this transmitter
};

// What a transmitter has been heard sending (for the setup page)
static const uint8_t KIND_WIND = 1, KIND_TEMP = 2, KIND_HUM = 4, KIND_RAIN = 8, KIND_SOLAR = 16, KIND_UV = 32;

struct BandInfo {
  const char *name;
  const uint32_t *frf;
  uint8_t channels;
};
extern const BandInfo BANDS[];
extern const uint8_t NUM_BANDS;

class DavisISSComponent : public Component,
                          public spi::SPIDevice<spi::BIT_ORDER_MSB_FIRST, spi::CLOCK_POLARITY_LOW,
                                                spi::CLOCK_PHASE_LEADING, spi::DATA_RATE_4MHZ> {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  void set_reset_pin(InternalGPIOPin *pin) { this->reset_pin_ = pin; }
  void set_dio0_pin(InternalGPIOPin *pin) { this->dio0_pin_ = pin; }
  void set_iss_id(uint8_t id) { this->iss_id_ = id; }
  void set_wind_id(uint8_t id) { this->wind_id_ = id; }
  void set_rain_tip_mm(float mm) { this->rain_tip_mm_ = mm; }
  void set_freq_offset(int32_t hz) { this->freq_offset_hz_ = hz; }
  // Board version: true = 915 MHz (Americas, Australia, NZ, Asia), false = 868 MHz (Europe, India)
  void set_high_band_board(bool high) { this->high_board_ = high; }
  // Region: -1 = auto, else index into BANDS
  void set_region(int region);
  int region() const { return this->region_setting_; }
  const char *band_name() const;
  bool band_searching() const { return this->region_setting_ < 0 && !this->band_confirmed_; }
  uint8_t iss_id() const { return this->iss_id_; }
  uint8_t wind_id() const { return this->wind_id_; }
  // Transmitters heard in the last 10 minutes, e.g. "ID1 -78 dBm: temperature, humidity, wind, rain"
  std::string heard_summary() const;
  // Signal strength of the configured transmitters (NAN if not heard)
  float station_rssi(uint8_t id) const;
  bool station_battery_low(uint8_t id) const;

  void set_wind_speed_sensor(sensor::Sensor *s) { this->wind_speed_ = s; }
  void set_wind_direction_sensor(sensor::Sensor *s) { this->wind_direction_ = s; }
  void set_wind_gust_sensor(sensor::Sensor *s) { this->wind_gust_ = s; }
  void set_temperature_sensor(sensor::Sensor *s) { this->temperature_ = s; }
  void set_humidity_sensor(sensor::Sensor *s) { this->humidity_ = s; }
  void set_rain_total_sensor(sensor::Sensor *s) { this->rain_total_ = s; }
  void set_rain_rate_sensor(sensor::Sensor *s) { this->rain_rate_ = s; }
  void set_solar_sensor(sensor::Sensor *s) { this->solar_ = s; }
  void set_uv_sensor(sensor::Sensor *s) { this->uv_ = s; }
  void set_rssi_sensor(sensor::Sensor *s) { this->rssi_ = s; }
  void set_reception_iss_sensor(sensor::Sensor *s) { this->reception_iss_ = s; }
  void set_reception_wind_sensor(sensor::Sensor *s) { this->reception_wind_ = s; }
  void set_iss_battery_sensor(binary_sensor::BinarySensor *s) { this->iss_battery_ = s; }
  void set_wind_battery_sensor(binary_sensor::BinarySensor *s) { this->wind_battery_ = s; }
  void set_status_sensor(text_sensor::TextSensor *s) { this->status_ = s; }

  // For on-device displays
  float last_rssi() const { return this->last_rssi_; }
  float last_wind_mph() const { return this->last_wind_mph_; }
  int last_wind_dir() const { return this->last_wind_dir_; }
  float last_temp_c() const { return this->last_temp_c_; }
  uint32_t packets_ok() const { return this->packets_ok_; }
  uint32_t packets_bad() const { return this->packets_bad_; }
  std::string station_summary() const;

 protected:
  static void IRAM_ATTR gpio_intr(DavisISSComponent *arg);

  uint8_t read_reg_(uint8_t reg);
  void write_reg_(uint8_t reg, uint8_t value);
  void set_mode_(uint8_t mode);
  void tune_(uint8_t channel);
  void use_band_(uint8_t band);
  void next_search_band_();
  uint8_t nch_() const;
  uint32_t disc_step_ms_() const;
  void restart_rx_();
  void read_packet_(uint32_t ready_us);
  void handle_packet_(const uint8_t *p, uint32_t ready_us, float rssi);
  void check_missed_(uint32_t now);
  void schedule_(uint32_t now);
  void publish_reception_();
  int next_station_() const;

  static uint8_t reverse_bits_(uint8_t b);
  static uint16_t crc16_(const uint8_t *buf, uint8_t len, uint16_t crc = 0);

  InternalGPIOPin *reset_pin_{nullptr};
  InternalGPIOPin *dio0_pin_{nullptr};
  HighFrequencyLoopRequester high_freq_;

  uint8_t iss_id_{0};   // 1-8, 0 = none configured
  uint8_t wind_id_{0};  // 1-8, 0 = none configured
  float rain_tip_mm_{0.2f};
  int32_t freq_offset_hz_{0};
  bool high_board_{false};
  int region_setting_{-1};
  uint8_t band_{1};              // index into BANDS currently in use
  bool band_confirmed_{false};
  bool radio_ready_{false};      // SPI and radio set up   // a transmitter has been tracked in this band
  uint8_t search_pos_{0};        // position in the auto-search list
  uint32_t band_since_{0};       // millis() this band was selected
  ESPPreferenceObject band_pref_;

  Station stations_[MAX_STATIONS];
  uint8_t current_channel_{255};
  uint8_t disc_channel_{0};
  uint32_t disc_changed_{0};

  volatile uint32_t ready_us_{0};
  volatile bool ready_{false};
  bool rssi_captured_{false};
  uint32_t armed_for_{0};        // next_rx the receiver was last freshly armed for
  uint32_t preamble_since_{0};   // micros() a preamble was first seen without a sync word
  uint32_t false_triggers_{0};
  float rssi_at_sync_{0};

  float last_rssi_{NAN};
  float last_wind_mph_{NAN};
  int last_wind_dir_{-1};
  float last_temp_c_{NAN};
  uint32_t packets_ok_{0};
  uint32_t packets_bad_{0};

  int16_t last_rain_counter_{-1};
  float rain_total_mm_{0};
  uint32_t last_reception_publish_{0};

  sensor::Sensor *wind_speed_{nullptr};
  sensor::Sensor *wind_direction_{nullptr};
  sensor::Sensor *wind_gust_{nullptr};
  sensor::Sensor *temperature_{nullptr};
  sensor::Sensor *humidity_{nullptr};
  sensor::Sensor *rain_total_{nullptr};
  sensor::Sensor *rain_rate_{nullptr};
  sensor::Sensor *solar_{nullptr};
  sensor::Sensor *uv_{nullptr};
  sensor::Sensor *rssi_{nullptr};
  sensor::Sensor *reception_iss_{nullptr};
  sensor::Sensor *reception_wind_{nullptr};
  binary_sensor::BinarySensor *iss_battery_{nullptr};
  binary_sensor::BinarySensor *wind_battery_{nullptr};
  text_sensor::TextSensor *status_{nullptr};
};

}  // namespace davis_iss
}  // namespace esphome
