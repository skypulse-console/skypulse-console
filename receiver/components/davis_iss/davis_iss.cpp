#include "davis_iss.h"
#include "bands.h"
#include "esphome/core/preferences.h"
#include "esphome/core/log.h"
#include <cinttypes>
#include <cmath>

namespace esphome {
namespace davis_iss {

static const char *const TAG = "davis_iss";

// SX1276 FSK register map
static const uint8_t REG_FIFO = 0x00;
static const uint8_t REG_OP_MODE = 0x01;
static const uint8_t REG_BITRATE_MSB = 0x02;
static const uint8_t REG_BITRATE_LSB = 0x03;
static const uint8_t REG_FDEV_MSB = 0x04;
static const uint8_t REG_FDEV_LSB = 0x05;
static const uint8_t REG_FRF_MSB = 0x06;
static const uint8_t REG_FRF_MID = 0x07;
static const uint8_t REG_FRF_LSB = 0x08;
static const uint8_t REG_LNA = 0x0C;
static const uint8_t REG_RX_CONFIG = 0x0D;
static const uint8_t REG_RSSI_VALUE = 0x11;
static const uint8_t REG_RX_BW = 0x12;
static const uint8_t REG_AFC_BW = 0x13;
static const uint8_t REG_AFC_FEI = 0x1A;
static const uint8_t REG_PREAMBLE_DETECT = 0x1F;
static const uint8_t REG_SYNC_CONFIG = 0x27;
static const uint8_t REG_SYNC_VALUE1 = 0x28;
static const uint8_t REG_SYNC_VALUE2 = 0x29;
static const uint8_t REG_PACKET_CONFIG_1 = 0x30;
static const uint8_t REG_PACKET_CONFIG_2 = 0x31;
static const uint8_t REG_PAYLOAD_LENGTH = 0x32;
static const uint8_t REG_IMAGE_CAL = 0x3B;
static const uint8_t REG_IRQ_FLAGS_1 = 0x3E;
static const uint8_t REG_IRQ_FLAGS_2 = 0x3F;
static const uint8_t REG_DIO_MAPPING_1 = 0x40;
static const uint8_t REG_VERSION = 0x42;

static const uint8_t MODE_SLEEP = 0x00;  // FSK, high frequency range
static const uint8_t MODE_STDBY = 0x01;
static const uint8_t MODE_RX = 0x05;
static const uint8_t RX_CONFIG = 0x1E;  // AFC + AGC auto, start on preamble detect

#define BAND(n, t) \
  { n, t, (uint8_t) (sizeof(t) / sizeof(t[0])) }
const BandInfo BANDS[] = {BAND("US", FRF_US), BAND("EU", FRF_EU), BAND("AU", FRF_AU),
                          BAND("NZ", FRF_NZ), BAND("JP", FRF_JP), BAND("IN", FRF_IN),
                          BAND("RU", FRF_RU), BAND("RU2", FRF_R2), BAND("TW", FRF_TW)};
const uint8_t NUM_BANDS = sizeof(BANDS) / sizeof(BANDS[0]);
// Auto-search order for each board version (most common first)
static const uint8_t SEARCH_868[] = {1, 6, 7, 5};
static const uint8_t SEARCH_915[] = {0, 2, 3, 8, 4};
static const uint32_t HOP_MS = 3100;  // slowest transmitter (ID 8) hops every ~3.06 s
static const uint32_t CONFIRM_PACKETS = 4;  // tracked this many packets = band confirmed

static const int32_t LATE_US = 15000;        // a packet this late is counted as missed
static const int32_t TUNE_AHEAD_US = 60000;  // tune to a tracked station this long before it is due
static const int32_t REARM_AHEAD_US = 25000;  // restart the receiver this long before a packet is due
static const uint32_t FALSE_PREAMBLE_US = 6000;  // preamble with no sync word after this long = noise
static const uint16_t LOST_AFTER = 40;       // consecutive misses before a station is rediscovered

void IRAM_ATTR DavisISSComponent::gpio_intr(DavisISSComponent *arg) {
  arg->ready_us_ = micros();
  arg->ready_ = true;
}

uint8_t DavisISSComponent::read_reg_(uint8_t reg) {
  this->enable();
  this->write_byte(reg & 0x7F);
  uint8_t value = this->read_byte();
  this->disable();
  return value;
}

void DavisISSComponent::write_reg_(uint8_t reg, uint8_t value) {
  this->enable();
  this->write_byte(reg | 0x80);
  this->write_byte(value);
  this->disable();
}

void DavisISSComponent::set_mode_(uint8_t mode) { this->write_reg_(REG_OP_MODE, mode); }

void DavisISSComponent::tune_(uint8_t channel) {
  int32_t frf = (int32_t) BANDS[this->band_].frf[channel] + (int32_t) lroundf(this->freq_offset_hz_ / 61.03515625f);
  this->set_mode_(MODE_STDBY);
  this->write_reg_(REG_FRF_MSB, (frf >> 16) & 0xFF);
  this->write_reg_(REG_FRF_MID, (frf >> 8) & 0xFF);
  this->write_reg_(REG_FRF_LSB, frf & 0xFF);
  this->write_reg_(REG_IRQ_FLAGS_2, 0x10);  // clear FIFO
  this->set_mode_(MODE_RX);
  this->current_channel_ = channel;
  this->rssi_captured_ = false;
  this->preamble_since_ = 0;
}

void DavisISSComponent::restart_rx_() {
  this->write_reg_(REG_RX_CONFIG, RX_CONFIG | 0x40);  // RestartRxWithoutPllLock
  this->rssi_captured_ = false;
  this->preamble_since_ = 0;
}

void DavisISSComponent::setup() {
  this->reset_pin_->setup();
  this->reset_pin_->digital_write(false);
  delay(2);
  this->reset_pin_->digital_write(true);
  delay(10);

  this->spi_setup();

  uint8_t version = this->read_reg_(REG_VERSION);
  if (version != 0x12) {
    ESP_LOGE(TAG, "SX1276 not found (version 0x%02X)", version);
    this->mark_failed();
    return;
  }

  // FSK mode can only be selected from sleep
  this->set_mode_(MODE_SLEEP);
  delay(2);
  this->set_mode_(MODE_STDBY);
  delay(2);

  this->write_reg_(REG_BITRATE_MSB, 0x06);  // 19.2 kbps
  this->write_reg_(REG_BITRATE_LSB, 0x83);
  this->write_reg_(REG_FDEV_MSB, 0x00);  // 9.9 kHz deviation
  this->write_reg_(REG_FDEV_LSB, 0xA1);
  this->write_reg_(REG_LNA, 0x23);           // max gain, HF boost
  this->write_reg_(REG_RX_CONFIG, RX_CONFIG);
  this->write_reg_(REG_RX_BW, 0x0B);         // 50 kHz
  this->write_reg_(REG_AFC_BW, 0x0A);        // 100 kHz
  this->write_reg_(REG_AFC_FEI, 0x01);       // AFC auto clear
  this->write_reg_(REG_PREAMBLE_DETECT, 0xAA);  // on, 2 bytes, tolerance 10
  this->write_reg_(REG_SYNC_CONFIG, 0x51);   // auto restart, preamble 0xAA, sync on, 2 bytes
  this->write_reg_(REG_SYNC_VALUE1, 0xCB);
  this->write_reg_(REG_SYNC_VALUE2, 0x89);
  this->write_reg_(REG_PACKET_CONFIG_1, 0x00);  // fixed length, no hardware CRC
  this->write_reg_(REG_PACKET_CONFIG_2, 0x40);  // packet mode
  this->write_reg_(REG_PAYLOAD_LENGTH, PACKET_LEN);
  this->write_reg_(REG_DIO_MAPPING_1, 0x00);    // DIO0 = PayloadReady

  // Image calibration at the operating frequency (repeated by use_band_ on band changes)
  int32_t frf = BANDS[this->band_].frf[0];
  this->write_reg_(REG_FRF_MSB, (frf >> 16) & 0xFF);
  this->write_reg_(REG_FRF_MID, (frf >> 8) & 0xFF);
  this->write_reg_(REG_FRF_LSB, frf & 0xFF);
  this->write_reg_(REG_IMAGE_CAL, 0x40);
  uint32_t start = millis();
  while (this->read_reg_(REG_IMAGE_CAL) & 0x20) {
    if (millis() - start > 50) {
      ESP_LOGW(TAG, "Image calibration timed out");
      break;
    }
  }

  this->dio0_pin_->setup();
  this->dio0_pin_->attach_interrupt(&DavisISSComponent::gpio_intr, this, gpio::INTERRUPT_RISING_EDGE);

  this->high_freq_.start();
  this->radio_ready_ = true;
  this->band_pref_ = global_preferences->make_preference<uint8_t>(0xDA715B0D);
  uint8_t saved;
  if (this->region_setting_ >= 0) {
    this->use_band_(this->region_setting_);
    this->band_confirmed_ = true;
  } else if (this->band_pref_.load(&saved) && saved < NUM_BANDS) {
    this->use_band_(saved);  // found before: start there, keep searching if it goes quiet
  } else {
    this->search_pos_ = 0;
    this->use_band_(this->high_board_ ? SEARCH_915[0] : SEARCH_868[0]);
  }
  this->disc_changed_ = millis();
  this->tune_(this->disc_channel_);
}

uint8_t DavisISSComponent::nch_() const { return BANDS[this->band_].channels; }

// Listening on one channel for a full hop cycle is guaranteed to catch a transmitter
uint32_t DavisISSComponent::disc_step_ms_() const { return this->nch_() * HOP_MS + 2000; }

const char *DavisISSComponent::band_name() const { return BANDS[this->band_].name; }

void DavisISSComponent::use_band_(uint8_t band) {
  if (band >= NUM_BANDS)
    band = 1;
  this->band_ = band;
  this->band_since_ = millis();
  for (auto &st : this->stations_)
    st.tracked = false;
  this->disc_channel_ = 0;
  this->disc_changed_ = millis();
  this->current_channel_ = 255;
  if (!this->radio_ready_)
    return;
  // Image calibration at the new band
  uint32_t frf = BANDS[band].frf[0];
  this->set_mode_(MODE_STDBY);
  this->write_reg_(REG_FRF_MSB, (frf >> 16) & 0xFF);
  this->write_reg_(REG_FRF_MID, (frf >> 8) & 0xFF);
  this->write_reg_(REG_FRF_LSB, frf & 0xFF);
  this->write_reg_(REG_IMAGE_CAL, 0x40);
  uint32_t start = millis();
  while ((this->read_reg_(REG_IMAGE_CAL) & 0x20) && millis() - start < 50) {
  }
  ESP_LOGI(TAG, "Listening on the %s band (%u channels)", BANDS[band].name, BANDS[band].channels);
}

void DavisISSComponent::next_search_band_() {
  const uint8_t *list = this->high_board_ ? SEARCH_915 : SEARCH_868;
  uint8_t n = this->high_board_ ? sizeof(SEARCH_915) : sizeof(SEARCH_868);
  this->search_pos_ = (this->search_pos_ + 1) % n;
  this->use_band_(list[this->search_pos_]);
}

void DavisISSComponent::set_region(int region) {
  if (region >= (int) NUM_BANDS)
    region = -1;
  bool changed = region != this->region_setting_;
  this->region_setting_ = region;
  if (!changed)
    return;
  if (region >= 0) {
    this->band_confirmed_ = true;
    if (region != this->band_)
      this->use_band_(region);
  } else {
    this->band_confirmed_ = false;
    this->band_since_ = millis();
  }
}

float DavisISSComponent::station_rssi(uint8_t id) const {
  if (id < 1 || id > MAX_STATIONS || !this->stations_[id - 1].tracked)
    return NAN;
  return this->stations_[id - 1].rssi;
}

bool DavisISSComponent::station_battery_low(uint8_t id) const {
  return id >= 1 && id <= MAX_STATIONS && this->stations_[id - 1].battery_low;
}

std::string DavisISSComponent::heard_summary() const {
  static const char *const NAMES[] = {"wind", "temperature", "humidity", "rain", "solar", "UV"};
  std::string out;
  uint32_t now = millis();
  for (uint8_t i = 0; i < MAX_STATIONS; i++) {
    const Station &st = this->stations_[i];
    if (st.last_seen == 0 || now - st.last_seen > 600000)
      continue;
    char buf[40];
    snprintf(buf, sizeof(buf), "%sID%u (%.0f dBm):", out.empty() ? "" : "; ", i + 1, st.rssi);
    out += buf;
    bool first = true;
    for (uint8_t k = 0; k < 6; k++) {
      if (st.kinds & (1 << k)) {
        out += first ? " " : ", ";
        out += NAMES[k];
        first = false;
      }
    }
  }
  if (out.empty())
    return this->band_searching() ? "Searching for your station..." : "Nothing heard yet";
  return out;
}

void DavisISSComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "Davis ISS receiver (%s band, %u channels, region %s, %s MHz board)", this->band_name(),
                this->nch_(), this->region_setting_ < 0 ? "auto" : "fixed", this->high_board_ ? "915" : "868");
  LOG_PIN("  Reset pin: ", this->reset_pin_);
  LOG_PIN("  DIO0 pin: ", this->dio0_pin_);
  ESP_LOGCONFIG(TAG, "  ISS transmitter ID: %u", this->iss_id_);
  ESP_LOGCONFIG(TAG, "  Wind transmitter ID: %u", this->wind_id_);
  ESP_LOGCONFIG(TAG, "  Rain per bucket tip: %.2f mm", this->rain_tip_mm_);
  ESP_LOGCONFIG(TAG, "  Frequency offset: %" PRId32 " Hz", this->freq_offset_hz_);
  if (this->is_failed())
    ESP_LOGE(TAG, "  Radio not found");
}

void DavisISSComponent::loop() {
  uint32_t now = micros();

  uint8_t irq1 = this->read_reg_(REG_IRQ_FLAGS_1);
  // Signal strength is only meaningful while the packet is on air: grab it at sync detection
  if (!this->rssi_captured_ && (irq1 & 0x01)) {
    this->rssi_at_sync_ = -0.5f * this->read_reg_(REG_RSSI_VALUE);
    this->rssi_captured_ = true;
  }
  // Noise can trigger the preamble detector; the radio then freezes AFC/AGC on it and waits for a
  // sync word that never comes, deaf to the real packet. Restart the receiver when that happens.
  if ((irq1 & 0x02) && !(irq1 & 0x01)) {
    if (this->preamble_since_ == 0) {
      this->preamble_since_ = now | 1;
    } else if (now - this->preamble_since_ > FALSE_PREAMBLE_US) {
      this->restart_rx_();
      this->false_triggers_++;
    }
  } else {
    this->preamble_since_ = 0;
  }

  if (this->ready_) {
    this->read_packet_(this->ready_us_);
  } else if (this->dio0_pin_->digital_read()) {
    this->read_packet_(now);  // interrupt missed
  }

  now = micros();
  this->check_missed_(now);
  this->schedule_(now);

  if (millis() - this->last_reception_publish_ > 60000) {
    this->last_reception_publish_ = millis();
    this->publish_reception_();
  }
}

void DavisISSComponent::read_packet_(uint32_t ready_us) {
  uint8_t p[PACKET_LEN];
  this->enable();
  this->write_byte(REG_FIFO);
  for (auto &b : p)
    b = reverse_bits_(this->transfer_byte(0x00));
  this->disable();
  this->ready_ = false;

  float rssi = this->rssi_captured_ ? this->rssi_at_sync_ : -0.5f * this->read_reg_(REG_RSSI_VALUE);
  this->handle_packet_(p, ready_us, rssi);
  this->current_channel_ = 255;  // force a retune (also rearms the receiver)
}

void DavisISSComponent::handle_packet_(const uint8_t *p, uint32_t ready_us, float rssi) {
  uint16_t rx_crc = (uint16_t(p[6]) << 8) | p[7];
  if (rx_crc == 0 || crc16_(p, 6) != rx_crc) {
    this->packets_bad_++;
    ESP_LOGV(TAG, "Bad CRC on ch %u: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X", this->current_channel_, p[0],
             p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9]);
    return;
  }
  // Davis packets end in FF FF: reject chance CRC matches
  uint8_t zeros = 0;
  for (int i = 8; i < 10; i++)
    for (uint8_t m = 1; m; m <<= 1)
      if (!(p[i] & m))
        zeros++;
  if (zeros > 4) {
    this->packets_bad_++;
    return;
  }

  this->packets_ok_++;
  uint8_t idx = p[0] & 0x07;
  uint8_t id = idx + 1;  // console numbering
  Station &st = this->stations_[idx];
  bool was_tracked = st.tracked;
  st.tracked = true;
  st.interval = (41 + idx) * 62500UL;
  st.next_rx = ready_us + st.interval;
  st.channel = (this->current_channel_ < this->nch_() ? this->current_channel_ + 1 : 0) % this->nch_();
  st.misses = 0;
  st.received++;
  st.last_seen = millis();
  st.battery_low = p[0] & 0x08;
  st.rssi = rssi;
  this->last_rssi_ = rssi;
  if (p[2] != 0)
    st.kinds |= KIND_WIND;
  switch (p[0] >> 4) {
    case 0x8: st.kinds |= KIND_TEMP; break;
    case 0xA: st.kinds |= KIND_HUM; break;
    case 0xE: case 0x5: st.kinds |= KIND_RAIN; break;
    case 0x6: st.kinds |= KIND_SOLAR; break;
    case 0x4: st.kinds |= KIND_UV; break;
    default: break;
  }
  if (!this->band_confirmed_ && st.received >= CONFIRM_PACKETS) {
    this->band_confirmed_ = true;
    uint8_t b = this->band_;
    this->band_pref_.save(&b);
    ESP_LOGI(TAG, "Region found: %s band", this->band_name());
  }

  if (!was_tracked)
    ESP_LOGI(TAG, "Found transmitter ID %u on channel %u (%.0f dBm)", id, this->current_channel_, rssi);
  ESP_LOGD(TAG, "ID %u ch %u %.0f dBm: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X", id,
           this->current_channel_, rssi, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9]);

  bool is_wind = this->wind_id_ == 0 || id == this->wind_id_;
  bool is_iss = this->iss_id_ == 0 || id == this->iss_id_;

  if (is_wind && this->wind_id_ != 0 && this->wind_battery_ != nullptr)
    this->wind_battery_->publish_state(st.battery_low);
  if (is_iss && this->iss_id_ != 0 && this->iss_battery_ != nullptr)
    this->iss_battery_->publish_state(st.battery_low);

  // Wind is in every packet; byte 2 == 0 means no anemometer on this transmitter
  if (is_wind && p[2] != 0) {
    float mph = p[1];
    int dir = 9 + (int) lroundf((p[2] - 1) * 342.0f / 255.0f);
    if (dir >= 360)
      dir -= 360;
    this->last_wind_mph_ = mph;
    this->last_wind_dir_ = dir;
    if (this->wind_speed_ != nullptr)
      this->wind_speed_->publish_state(mph);
    if (this->wind_direction_ != nullptr)
      this->wind_direction_->publish_state(dir);
  }

  uint8_t type = p[0] >> 4;
  if (type == 0x9 && is_wind) {  // 10-minute gust
    if (this->wind_gust_ != nullptr)
      this->wind_gust_->publish_state(p[3]);
    return;
  }
  if (!is_iss)
    return;

  switch (type) {
    case 0x8: {  // temperature
      if (p[3] == 0xFF)
        break;
      int16_t raw = (int16_t) ((uint16_t(p[3]) << 8) | p[4]) >> 4;
      float c = (raw / 10.0f - 32.0f) * 5.0f / 9.0f;
      this->last_temp_c_ = c;
      if (this->temperature_ != nullptr)
        this->temperature_->publish_state(roundf(c * 10.0f) / 10.0f);
      break;
    }
    case 0xA: {  // humidity
      float rh = (((p[4] >> 4) << 8) | p[3]) / 10.0f;
      if (rh > 0 && rh <= 100 && this->humidity_ != nullptr)
        this->humidity_->publish_state(roundf(rh));
      break;
    }
    case 0xE: {  // rain bucket tip counter, wraps at 128
      if (p[3] == 0x80)
        break;
      int16_t counter = p[3] & 0x7F;
      if (this->last_rain_counter_ >= 0) {
        int16_t delta = (counter - this->last_rain_counter_ + 128) % 128;
        if (delta > 0 && delta < 50)
          this->rain_total_mm_ += delta * this->rain_tip_mm_;
      }
      this->last_rain_counter_ = counter;
      if (this->rain_total_ != nullptr)
        this->rain_total_->publish_state(roundf(this->rain_total_mm_ * 100.0f) / 100.0f);
      break;
    }
    case 0x5: {  // time between bucket tips
      uint16_t raw = ((p[4] & 0x30) << 4) | p[3];
      float rate = 0;
      if (raw != 0x3FF) {
        float secs = (p[4] & 0x40) ? raw : raw / 16.0f;  // bit 6 set = light rain
        if (secs > 0)
          rate = this->rain_tip_mm_ * 3600.0f / secs;
      }
      if (this->rain_rate_ != nullptr)
        this->rain_rate_->publish_state(roundf(rate * 10.0f) / 10.0f);
      break;
    }
    case 0x6: {  // solar radiation
      uint16_t raw = ((uint16_t(p[3]) << 8) | p[4]) >> 6;
      if (raw < 0x3FE && this->solar_ != nullptr)
        this->solar_->publish_state(roundf(raw * 1.757936f));
      break;
    }
    case 0x4: {  // UV index
      uint16_t raw = ((uint16_t(p[3]) << 8) | p[4]) >> 6;
      if (raw < 0x3FF && this->uv_ != nullptr)
        this->uv_->publish_state(roundf(raw / 5.0f) / 10.0f);
      break;
    }
    default:
      break;
  }
}

void DavisISSComponent::check_missed_(uint32_t now) {
  for (uint8_t i = 0; i < MAX_STATIONS; i++) {
    Station &st = this->stations_[i];
    if (!st.tracked)
      continue;
    if ((int32_t) (now - st.next_rx) > LATE_US) {
      st.misses++;
      st.missed++;
      st.next_rx += st.interval;
      st.channel = (st.channel + 1) % this->nch_();
      if (st.misses > LOST_AFTER) {
        st.tracked = false;
        ESP_LOGW(TAG, "Lost transmitter ID %u, searching again", i + 1);
      }
    }
  }
}

int DavisISSComponent::next_station_() const {
  int best = -1;
  uint32_t now = micros();
  int32_t best_wait = INT32_MAX;
  for (uint8_t i = 0; i < MAX_STATIONS; i++) {
    const Station &st = this->stations_[i];
    if (!st.tracked)
      continue;
    int32_t wait = (int32_t) (st.next_rx - now);
    if (wait < best_wait) {
      best_wait = wait;
      best = i;
    }
  }
  return best;
}

void DavisISSComponent::schedule_(uint32_t now) {
  bool searching;
  if (this->iss_id_ == 0 && this->wind_id_ == 0) {
    searching = true;  // nothing configured: keep listening for any transmitter
  } else {
    searching = (this->iss_id_ != 0 && !this->stations_[this->iss_id_ - 1].tracked) ||
                (this->wind_id_ != 0 && !this->stations_[this->wind_id_ - 1].tracked);
  }

  int next = this->next_station_();
  uint8_t want;
  if (next >= 0 && (!searching || (int32_t) (this->stations_[next].next_rx - now) < TUNE_AHEAD_US)) {
    want = this->stations_[next].channel;
  } else {
    if (this->band_searching() && next < 0 && millis() - this->band_since_ > this->disc_step_ms_()) {
      this->next_search_band_();  // a whole hop cycle on this band with nothing: try the next region
      return;
    }
    if (millis() - this->disc_changed_ > this->disc_step_ms_()) {
      this->disc_channel_ = (this->disc_channel_ + 1) % this->nch_();
      this->disc_changed_ = millis();
    }
    want = this->disc_channel_;
  }
  if (want != this->current_channel_) {
    this->tune_(want);
  } else if (next >= 0 && want == this->stations_[next].channel) {
    // Same channel as before: re-arm the receiver fresh just before the packet is due
    const Station &st = this->stations_[next];
    if (this->armed_for_ != st.next_rx && (int32_t) (st.next_rx - now) < REARM_AHEAD_US) {
      this->restart_rx_();
      this->armed_for_ = st.next_rx;
    }
  }
}

void DavisISSComponent::publish_reception_() {
  static uint32_t prev_rx[MAX_STATIONS] = {0};
  static uint32_t prev_miss[MAX_STATIONS] = {0};
  auto pct = [&](uint8_t id) -> float {
    if (id == 0)
      return NAN;
    Station &st = this->stations_[id - 1];
    uint32_t rx = st.received - prev_rx[id - 1];
    uint32_t miss = st.missed - prev_miss[id - 1];
    if (rx + miss == 0)
      return 0;
    return roundf(100.0f * rx / (rx + miss));
  };
  ESP_LOGI(TAG, "Last minute: ISS %.0f%%, anemometer %.0f%%, noise resets %" PRIu32, pct(this->iss_id_),
           pct(this->wind_id_), this->false_triggers_);
  if (this->reception_iss_ != nullptr && this->iss_id_ != 0)
    this->reception_iss_->publish_state(pct(this->iss_id_));
  if (this->reception_wind_ != nullptr && this->wind_id_ != 0)
    this->reception_wind_->publish_state(pct(this->wind_id_));
  for (uint8_t i = 0; i < MAX_STATIONS; i++) {
    prev_rx[i] = this->stations_[i].received;
    prev_miss[i] = this->stations_[i].missed;
  }
  if (this->rssi_ != nullptr && !std::isnan(this->last_rssi_))
    this->rssi_->publish_state(this->last_rssi_);
  if (this->status_ != nullptr)
    this->status_->publish_state(this->station_summary());
}

std::string DavisISSComponent::station_summary() const {
  std::string out;
  for (uint8_t i = 0; i < MAX_STATIONS; i++) {
    const Station &st = this->stations_[i];
    if (!st.tracked)
      continue;
    char buf[48];
    uint32_t total = st.received + st.missed;
    snprintf(buf, sizeof(buf), "%sID%u %u%%%s", out.empty() ? "" : ", ", i + 1,
             total ? (unsigned) (100 * st.received / total) : 0, st.battery_low ? " batt!" : "");
    out += buf;
  }
  return out.empty() ? "searching" : out;
}

uint8_t DavisISSComponent::reverse_bits_(uint8_t b) {
  b = ((b & 0xF0) >> 4) | ((b & 0x0F) << 4);
  b = ((b & 0xCC) >> 2) | ((b & 0x33) << 2);
  b = ((b & 0xAA) >> 1) | ((b & 0x55) << 1);
  return b;
}

uint16_t DavisISSComponent::crc16_(const uint8_t *buf, uint8_t len, uint16_t crc) {
  while (len--) {
    crc ^= uint16_t(*buf++) << 8;
    for (int i = 0; i < 8; i++)
      crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
  }
  return crc;
}

}  // namespace davis_iss
}  // namespace esphome
