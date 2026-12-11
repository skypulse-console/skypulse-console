#pragma once
// Units chosen on the receiver's settings page. The receiver sends readings in
// metric (wind in mph) plus "units":"C,mph,mm,hPa"; the display converts only
// when it shows a value, so its own logic stays in one set of units.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace units {

struct Choice {
  bool fahrenheit{false};
  int wind{0};  // 0 mph, 1 km/h, 2 m/s, 3 knots
  bool inches{false};
  bool inhg{false};
};
inline Choice &choice() {
  static Choice c;
  return c;
}

// "F,kmh,in,inHg" -> true if anything changed
inline bool set(const std::string &s) {
  Choice n;
  size_t a = 0;
  int field = 0;
  while (a <= s.size() && field < 4) {
    size_t b = s.find(',', a);
    std::string v = s.substr(a, b == std::string::npos ? std::string::npos : b - a);
    if (field == 0) n.fahrenheit = v == "F";
    if (field == 1) n.wind = v == "kmh" ? 1 : v == "ms" ? 2 : v == "kn" ? 3 : 0;
    if (field == 2) n.inches = v == "in";
    if (field == 3) n.inhg = v == "inHg";
    field++;
    if (b == std::string::npos) break;
    a = b + 1;
  }
  Choice &c = choice();
  bool changed = n.fahrenheit != c.fahrenheit || n.wind != c.wind || n.inches != c.inches || n.inhg != c.inhg;
  c = n;
  return changed;
}

inline std::string fmt(const char *f, float v) {
  char b[32];
  snprintf(b, sizeof(b), f, v);
  return b;
}

// Temperature (from °C)
inline float temp(float c) { return choice().fahrenheit ? c * 1.8f + 32.0f : c; }
inline std::string temp_str(float c) { return std::isnan(c) ? std::string("--") : fmt("%.1f°", temp(c)); }
inline std::string temp_whole(float c) { return std::isnan(c) ? std::string("") : fmt("%.0f°", temp(c)); }

// Wind (from mph)
inline float wind(float mph) {
  switch (choice().wind) {
    case 1: return mph * 1.609344f;
    case 2: return mph * 0.44704f;
    case 3: return mph * 0.868976f;
    default: return mph;
  }
}
inline const char *wind_unit() {
  static const char *const n[] = {"mph", "km/h", "m/s", "kn"};
  return n[choice().wind & 3];
}
inline const char *wind_caption() {
  static const char *const n[] = {"MPH", "KM/H", "M/S", "KNOTS"};
  return n[choice().wind & 3];
}
inline std::string wind_str(float mph) { return std::isnan(mph) ? std::string("--") : fmt("%.0f", wind(mph)); }

// Rain (from mm)
inline float rain(float mm) { return choice().inches ? mm / 25.4f : mm; }
inline const char *rain_unit() { return choice().inches ? "in" : "mm"; }
inline const char *rate_unit() { return choice().inches ? "in/h" : "mm/h"; }
inline std::string rain_str(float mm) {
  if (std::isnan(mm)) return "--";
  return choice().inches ? fmt("%.2f", rain(mm)) : fmt("%.1f", mm);
}
// Large totals (this year): fewer decimals
inline std::string rain_total_str(float mm) {
  if (std::isnan(mm)) return "--";
  return choice().inches ? fmt("%.1f", rain(mm)) : fmt("%.0f", mm);
}

// Pressure (from hPa)
inline float press(float hpa) { return choice().inhg ? hpa * 0.0295300f : hpa; }
inline const char *press_unit() { return choice().inhg ? "inHg" : "hPa"; }
inline std::string press_str(float hpa) {
  if (std::isnan(hpa)) return "--";
  return choice().inhg ? fmt("%.2f", press(hpa)) : fmt("%.0f", hpa);
}

}  // namespace units
