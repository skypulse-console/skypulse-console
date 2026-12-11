#pragma once
// History charts for the weather console: parses Home Assistant's
// /api/history/period response and draws a line (with a soft gradient fill)
// or bar chart with LVGL objects. Used from weather-display.yaml.

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include "lvgl.h"
#include "units.h"

namespace wchart {

enum Kind { TEMP = 0, HUM = 1, WIND = 2, RATE = 3, RAIN_TODAY = 4, RAIN_DAILY = 5, RAIN_MONTHLY = 6, PRESSURE = 7 };

// snprintf into a std::string
inline std::string str_sprintf_safe(const char *f, ...) {
  char buf[64];
  va_list ap;
  va_start(ap, f);
  vsnprintf(buf, sizeof(buf), f, ap);
  va_end(ap);
  return buf;
}

struct Sample {
  uint32_t t;  // unix seconds
  float v;
};

// Filled by the HTTP responses, read by render()
inline std::vector<Sample> &primary() { static std::vector<Sample> v; return v; }
inline std::vector<Sample> &secondary() { static std::vector<Sample> v; return v; }

// ---------------------------------------------------------------------------
// Time helpers
// ---------------------------------------------------------------------------
inline int64_t days_from_civil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned) (y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (int64_t) era * 146097 + (int64_t) doe - 719468;
}

// "2026-12-02T21:49:30.123456+00:00" (Home Assistant always answers in UTC)
inline bool parse_iso_utc(const char *s, uint32_t &out) {
  int y, mo, d, h, mi, se;
  if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &se) != 6)
    return false;
  out = (uint32_t) (days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + se);
  return true;
}

// For the request URL: 2026-12-01T22:00:00%2B00:00
inline std::string iso_url(time_t t) {
  struct tm g;
  gmtime_r(&t, &g);
  char buf[40];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S%%2B00:00", &g);
  return buf;
}

inline time_t local_midnight(time_t t) {
  struct tm l;
  localtime_r(&t, &l);
  l.tm_hour = l.tm_min = l.tm_sec = 0;
  l.tm_isdst = -1;
  return mktime(&l);
}

// Time window for each chart: [start, end]
inline void window(int kind, time_t now, time_t &start, time_t &end) {
  if (kind == RAIN_TODAY) {
    start = local_midnight(now);
    end = start + 86400;
  } else if (kind == RAIN_DAILY) {
    start = local_midnight(now) - 9 * 86400;
    end = now;
  } else {
    start = now - 86400;
    end = now;
  }
}

inline std::string history_url(const std::string &base, const std::string &entity, int kind) {
  time_t now = ::time(nullptr), start, end;
  window(kind, now, start, end);
  return base + "/api/history/period/" + iso_url(start) + "?filter_entity_id=" + entity +
         "&end_time=" + iso_url(now) + "&minimal_response&no_attributes";
}

// ---------------------------------------------------------------------------
// Parsing: scan for "state":"x" ... "last_changed":"..." pairs. Avoids building
// a JSON document for responses that can run to 100+ kB.
// ---------------------------------------------------------------------------
inline size_t parse_history(const std::string &body, std::vector<Sample> &out) {
  out.clear();
  static const char K_STATE[] = "\"state\":\"";
  static const char K_CHANGED[] = "\"last_changed\":\"";
  size_t pos = 0;
  while ((pos = body.find(K_STATE, pos)) != std::string::npos) {
    pos += sizeof(K_STATE) - 1;
    const char *vs = body.c_str() + pos;
    char *ve;
    float v = strtof(vs, &ve);
    bool numeric = ve != vs && *ve == '"';
    size_t lc = body.find(K_CHANGED, pos);
    if (lc == std::string::npos)
      break;
    // Don't pair with the next entry's timestamp
    size_t next_state = body.find(K_STATE, pos);
    if (next_state != std::string::npos && next_state < lc)
      continue;
    uint32_t t;
    if (numeric && std::isfinite(v) && parse_iso_utc(body.c_str() + lc + sizeof(K_CHANGED) - 1, t))
      out.push_back({t, v});
    pos = lc;
  }
  return out.size();
}

// Monthly rain: the "series" attribute of the 12-month sensor, e.g.
// "x;x;61.4;...;22.4" (oldest first, x = no record). Sample.t is the index.
inline std::string states_url(const std::string &base, const std::string &entity) {
  return base + "/api/states/" + entity;
}
inline size_t parse_series(const std::string &body, std::vector<Sample> &out) {
  out.clear();
  static const char K[] = "\"series\":\"";
  size_t pos = body.find(K);
  if (pos == std::string::npos)
    return 0;
  const char *p = body.c_str() + pos + sizeof(K) - 1;
  for (uint32_t i = 0; i < 12 && *p && *p != '"'; i++) {
    char *e;
    float v = strtof(p, &e);
    out.push_back({i, e != p ? v : NAN});
    p = e != p ? e : p + 1;
    while (*p && *p != ';' && *p != '"') p++;
    if (*p == ';') p++;
  }
  return out.size();
}

// ---------------------------------------------------------------------------
// Binning
// ---------------------------------------------------------------------------
enum Agg { AVG, MAX, LAST };

// n bins over [start, start + n * step). Bins after `upto` stay NAN.
// Empty bins carry the previous value (a sensor only reports changes).
inline std::vector<float> bin(const std::vector<Sample> &s, time_t start, int step, int n, Agg agg, time_t upto) {
  std::vector<float> out(n, NAN);
  std::vector<int> cnt(n, 0);
  float carry = NAN;
  size_t i = 0;
  while (i < s.size() && (time_t) s[i].t < start)
    carry = s[i++].v;  // value at the window start
  for (int b = 0; b < n; b++) {
    time_t b0 = start + (time_t) b * step, b1 = b0 + step;
    if (b0 > upto)
      break;
    float acc = 0, mx = NAN, last = NAN;
    int c = 0;
    while (i < s.size() && (time_t) s[i].t < b1) {
      float v = s[i].v;
      acc += v;
      mx = std::isnan(mx) ? v : std::max(mx, v);
      last = v;
      c++;
      i++;
    }
    if (c) {
      // include the value carried in, so a single change doesn't jump the average
      if (agg == AVG)
        out[b] = std::isnan(carry) ? acc / c : (acc + carry) / (c + 1);
      else if (agg == MAX)
        out[b] = mx;
      else
        out[b] = last;
      carry = last;
    } else {
      out[b] = carry;
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------
static const int AREA_W = 976, AREA_H = 300;
static const int PLOT_X = 64, PLOT_Y = 10, PLOT_W = 888, PLOT_H = 236;
static const int MAX_BARS = 144;

struct Ui {
  lv_obj_t *area;  // container the chart is drawn into (AREA_W x AREA_H)
  lv_obj_t *cap[3], *val[3], *sub[3];  // three headline figures
  const lv_font_t *axis_font;
  const lv_font_t *label_font;
};

struct Objs {
  bool made = false;
  lv_obj_t *grid[4], *ylab[4], *xlab[12];
  lv_obj_t *bars[MAX_BARS];
  lv_obj_t *barlab[12];
  lv_obj_t *line1, *line2, *now_dot, *empty;
  lv_point_precise_t pts1[MAX_BARS], pts2[MAX_BARS];
};
inline Objs &objs() { static Objs o; return o; }

inline lv_obj_t *plain(lv_obj_t *parent) {
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
  return o;
}

inline lv_obj_t *text(lv_obj_t *parent, const lv_font_t *f, uint32_t color) {
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_set_style_text_font(l, f, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
  lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
  return l;
}

inline void make(const Ui &ui) {
  Objs &o = objs();
  if (o.made)
    return;
  o.made = true;
  for (int k = 0; k < 4; k++) {
    o.grid[k] = plain(ui.area);
    lv_obj_set_size(o.grid[k], PLOT_W, 1);
    lv_obj_set_style_bg_color(o.grid[k], lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(o.grid[k], 26, 0);
    o.ylab[k] = text(ui.area, ui.axis_font, 0xA9B4C4);
  }
  for (int k = 0; k < MAX_BARS; k++) {
    o.bars[k] = plain(ui.area);
    lv_obj_set_style_radius(o.bars[k], 0, 0);
  }
  for (int k = 0; k < 12; k++) {
    o.xlab[k] = text(ui.area, ui.axis_font, 0xA9B4C4);
    o.barlab[k] = text(ui.area, ui.axis_font, 0xF8FAFC);
  }
  o.line2 = lv_line_create(ui.area);
  o.line1 = lv_line_create(ui.area);
  for (lv_obj_t *l : {o.line1, o.line2}) {
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(l, PLOT_X, PLOT_Y);
    lv_obj_set_style_line_rounded(l, true, 0);
  }
  o.now_dot = plain(ui.area);
  lv_obj_set_size(o.now_dot, 12, 12);
  lv_obj_set_style_radius(o.now_dot, 6, 0);
  lv_obj_set_style_bg_opa(o.now_dot, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(o.now_dot, 3, 0);
  lv_obj_set_style_border_color(o.now_dot, lv_color_hex(0x0A1322), 0);
  o.empty = text(ui.area, ui.label_font, 0xA9B4C4);
  lv_obj_align(o.empty, LV_ALIGN_CENTER, 0, -20);
}

inline void hide_all() {
  Objs &o = objs();
  if (!o.made)
    return;
  for (int k = 0; k < 4; k++) {
    lv_obj_add_flag(o.grid[k], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(o.ylab[k], LV_OBJ_FLAG_HIDDEN);
  }
  for (int k = 0; k < MAX_BARS; k++)
    lv_obj_add_flag(o.bars[k], LV_OBJ_FLAG_HIDDEN);
  for (int k = 0; k < 12; k++) {
    lv_obj_add_flag(o.xlab[k], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(o.barlab[k], LV_OBJ_FLAG_HIDDEN);
  }
  lv_obj_add_flag(o.line1, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(o.line2, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(o.now_dot, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(o.empty, LV_OBJ_FLAG_HIDDEN);
}

// Shown while loading or when something went wrong
inline void message(const Ui &ui, const char *msg) {
  make(ui);
  hide_all();
  for (int k = 0; k < 3; k++) {
    lv_label_set_text(ui.cap[k], "");
    lv_label_set_text(ui.val[k], "");
    lv_label_set_text(ui.sub[k], "");
  }
  lv_label_set_text(objs().empty, msg);
  lv_obj_remove_flag(objs().empty, LV_OBJ_FLAG_HIDDEN);
}

// Rounds the axis to 4 tidy gridlines
inline void nice_axis(float lo, float hi, bool from_zero, float min_span, float &y0, float &step) {
  if (from_zero)
    lo = std::min(0.0f, lo);
  if (hi - lo < min_span) {
    float mid = from_zero ? lo + min_span / 2 : (hi + lo) / 2;
    lo = from_zero ? lo : mid - min_span / 2;
    hi = from_zero ? lo + min_span : mid + min_span / 2;
  }
  float raw = (hi - lo) / 3.0f;
  float mag = powf(10.0f, floorf(log10f(raw)));
  static const float steps[] = {1, 2, 2.5f, 5, 10};
  for (float m : steps) {
    step = m * mag;
    y0 = floorf(lo / step) * step;
    if (y0 + 3 * step >= hi - 1e-4f)
      return;
  }
  step = 10 * mag;
  y0 = floorf(lo / step) * step;
}

inline std::string fmt(int kind, float v) {
  switch (kind) {
    case TEMP: return str_sprintf_safe("%.1f°", v);
    case HUM: return str_sprintf_safe("%.0f%%", v);
    case PRESSURE: return str_sprintf_safe(units::choice().inhg ? "%.2f" : "%.1f", v);
    case WIND: return str_sprintf_safe("%.0f", v);
    default: return str_sprintf_safe(units::choice().inches ? "%.2f" : "%.1f", v);
  }
}

inline std::string axis_fmt(int kind, float v, float step) {
  char buf[16];
  if (step < 0.1f && kind != HUM)
    snprintf(buf, sizeof(buf), "%.2f", v);
  else if (step < 1.0f && kind != HUM)
    snprintf(buf, sizeof(buf), "%.1f", v);
  else
    snprintf(buf, sizeof(buf), "%.0f", v);
  return buf;
}

inline std::string hhmm(time_t t) {
  struct tm l;
  localtime_r(&t, &l);
  char buf[8];
  strftime(buf, sizeof(buf), "%H:%M", &l);
  return buf;
}

inline void set_figure(const Ui &ui, int k, const char *cap, const std::string &val, const std::string &sub) {
  lv_label_set_text(ui.cap[k], cap);
  lv_label_set_text(ui.val[k], val.c_str());
  lv_label_set_text(ui.sub[k], sub.c_str());
}

inline uint32_t colour(int kind) {
  switch (kind) {
    case TEMP: return 0xFB923C;
    case HUM: return 0x22D3EE;
    case WIND: return 0xFBBF24;
    case PRESSURE: return 0xC4B5FD;
    default: return 0x38BDF8;
  }
}

inline void render(const Ui &ui, int kind) {
  make(ui);
  hide_all();
  Objs &o = objs();
  // History arrives in metric (wind in mph): show it in the chosen units
  auto conv = [kind](float v) {
    if (std::isnan(v)) return v;
    switch (kind) {
      case TEMP: return units::temp(v);
      case WIND: return units::wind(v);
      case PRESSURE: return units::press(v);
      case HUM: return v;
      default: return units::rain(v);
    }
  };
  for (auto &x : primary()) x.v = conv(x.v);
  for (auto &x : secondary()) x.v = conv(x.v);
  const std::vector<Sample> &a = primary();
  const bool inch = units::choice().inches;
  const float r01 = units::rain(0.1f);  // "a measurable amount" in the rain unit
  time_t now = ::time(nullptr), start, end;
  window(kind, now, start, end);
  const uint32_t col = colour(kind);

  // ---- daily rain: one bar per day, from the daily meter's peak ----------
  if (kind == RAIN_DAILY) {
    float day[10];
    for (int d = 0; d < 10; d++) {
      time_t d0 = start + d * 86400;
      float mx = 0;
      for (const auto &s : a)
        if ((time_t) s.t >= d0 && (time_t) s.t < d0 + 86400)
          mx = std::max(mx, s.v);
      day[d] = mx;
    }
    float hi = 0, total = 0;
    int wettest = 0, dry = 0;
    for (int d = 0; d < 10; d++) {
      total += day[d];
      if (day[d] > hi) { hi = day[d]; wettest = d; }
      if (day[d] < r01) dry++;
    }
    float y0, step;
    nice_axis(0, hi, true, units::rain(2.0f), y0, step);
    float ytop = y0 + 3 * step;
    for (int k = 0; k < 4; k++) {
      int y = PLOT_Y + PLOT_H - (int) lroundf(PLOT_H * k / 3.0f);
      lv_obj_set_pos(o.grid[k], PLOT_X, y);
      lv_obj_remove_flag(o.grid[k], LV_OBJ_FLAG_HIDDEN);
      lv_label_set_text(o.ylab[k], axis_fmt(kind, y0 + k * step, step).c_str());
      lv_obj_align_to(o.ylab[k], o.grid[k], LV_ALIGN_OUT_LEFT_MID, -12, 0);
      lv_obj_remove_flag(o.ylab[k], LV_OBJ_FLAG_HIDDEN);
    }
    const int slot = PLOT_W / 10, bw = slot - 26;
    static const char *const wd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    for (int d = 0; d < 10; d++) {
      int h = (int) lroundf(PLOT_H * (day[d] - y0) / (ytop - y0));
      h = std::max(h, day[d] > 0 ? 3 : 2);
      lv_obj_t *b = o.bars[d];
      lv_obj_set_pos(b, PLOT_X + d * slot + 13, PLOT_Y + PLOT_H - h);
      lv_obj_set_size(b, bw, h);
      lv_obj_set_style_radius(b, 8, 0);
      lv_obj_set_style_bg_color(b, lv_color_hex(col), 0);
      lv_obj_set_style_bg_grad_color(b, lv_color_hex(0x0EA5E9), 0);
      lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
      lv_obj_set_style_bg_opa(b, day[d] > 0 ? LV_OPA_COVER : 60, 0);
      lv_obj_remove_flag(b, LV_OBJ_FLAG_HIDDEN);
      if (day[d] >= r01) {
        lv_label_set_text(o.barlab[d], str_sprintf_safe(inch ? "%.2f" : "%.1f", day[d]).c_str());
        lv_obj_align_to(o.barlab[d], b, LV_ALIGN_OUT_TOP_MID, 0, -6);
        lv_obj_remove_flag(o.barlab[d], LV_OBJ_FLAG_HIDDEN);
      }
      time_t d0 = start + d * 86400 + 43200;
      struct tm l;
      localtime_r(&d0, &l);
      lv_label_set_text(o.xlab[d], d == 9 ? "Today" : wd[l.tm_wday]);
      lv_obj_set_pos(o.xlab[d], 0, 0);
      lv_obj_update_layout(o.xlab[d]);
      lv_obj_set_pos(o.xlab[d], PLOT_X + d * slot + slot / 2 - lv_obj_get_width(o.xlab[d]) / 2, PLOT_Y + PLOT_H + 14);
      lv_obj_remove_flag(o.xlab[d], LV_OBJ_FLAG_HIDDEN);
    }
    time_t wt = start + wettest * 86400 + 43200;
    struct tm wl;
    localtime_r(&wt, &wl);
    char wbuf[24];
    strftime(wbuf, sizeof(wbuf), "%a %d %b", &wl);
    set_figure(ui, 0, "10-DAY TOTAL", str_sprintf_safe(inch ? "%.2f" : "%.1f", total), units::rain_unit());
    set_figure(ui, 1, "WETTEST DAY", str_sprintf_safe(inch ? "%.2f" : "%.1f", hi), std::string(units::rain_unit()) + "  ·  " + wbuf);
    set_figure(ui, 2, "DRY DAYS", str_sprintf_safe("%d", dry), "of the last 10");
    return;
  }

  // ---- monthly rain: 12 bars, oldest month first -------------------------
  if (kind == RAIN_MONTHLY) {
    if (a.size() != 12) {
      message(ui, "No monthly totals yet");
      return;
    }
    float hi = 0, total = 0;
    int wettest = -1, known = 0;
    for (int m = 0; m < 12; m++) {
      if (std::isnan(a[m].v)) continue;
      known++;
      total += a[m].v;
      if (wettest < 0 || a[m].v > hi) { hi = a[m].v; wettest = m; }
    }
    float y0, step;
    nice_axis(0, hi, true, units::rain(10.0f), y0, step);
    float ytop = y0 + 3 * step;
    for (int k = 0; k < 4; k++) {
      int y = PLOT_Y + PLOT_H - (int) lroundf(PLOT_H * k / 3.0f);
      lv_obj_set_pos(o.grid[k], PLOT_X, y);
      lv_obj_remove_flag(o.grid[k], LV_OBJ_FLAG_HIDDEN);
      lv_label_set_text(o.ylab[k], axis_fmt(kind, y0 + k * step, step).c_str());
      lv_obj_align_to(o.ylab[k], o.grid[k], LV_ALIGN_OUT_LEFT_MID, -12, 0);
      lv_obj_remove_flag(o.ylab[k], LV_OBJ_FLAG_HIDDEN);
    }
    struct tm nl;
    localtime_r(&now, &nl);
    static const char *const mn[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                     "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    auto month_of = [&](int m) { return ((nl.tm_mon - (11 - m)) % 12 + 12) % 12; };
    const int slot = PLOT_W / 12, bw = slot - 22;
    for (int m = 0; m < 12; m++) {
      float v = a[m].v;
      bool have = !std::isnan(v);
      int h = have ? (int) lroundf(PLOT_H * (v - y0) / (ytop - y0)) : 0;
      h = std::max(h, have && v > 0 ? 3 : 2);
      lv_obj_t *b = o.bars[m];
      lv_obj_set_pos(b, PLOT_X + m * slot + 11, PLOT_Y + PLOT_H - h);
      lv_obj_set_size(b, bw, h);
      lv_obj_set_style_radius(b, 8, 0);
      lv_obj_set_style_bg_color(b, lv_color_hex(m == 11 ? 0x7DD3FC : col), 0);
      lv_obj_set_style_bg_grad_color(b, lv_color_hex(0x0EA5E9), 0);
      lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
      lv_obj_set_style_bg_opa(b, have ? LV_OPA_COVER : 40, 0);
      lv_obj_remove_flag(b, LV_OBJ_FLAG_HIDDEN);
      if (have) {
        lv_label_set_text(o.barlab[m], str_sprintf_safe(v >= 100 ? "%.0f" : "%.1f", v).c_str());
        lv_obj_align_to(o.barlab[m], b, LV_ALIGN_OUT_TOP_MID, 0, -6);
        lv_obj_remove_flag(o.barlab[m], LV_OBJ_FLAG_HIDDEN);
      }
      lv_label_set_text(o.xlab[m], mn[month_of(m)]);
      lv_obj_set_pos(o.xlab[m], 0, 0);
      lv_obj_update_layout(o.xlab[m]);
      lv_obj_set_pos(o.xlab[m], PLOT_X + m * slot + slot / 2 - lv_obj_get_width(o.xlab[m]) / 2, PLOT_Y + PLOT_H + 14);
      lv_obj_remove_flag(o.xlab[m], LV_OBJ_FLAG_HIDDEN);
    }
    set_figure(ui, 0, "THIS MONTH", std::isnan(a[11].v) ? std::string("--") : str_sprintf_safe(inch ? "%.2f" : "%.1f", a[11].v), units::rain_unit());
    set_figure(ui, 1, "LAST 12 MONTHS", str_sprintf_safe("%.0f", total),
               known == 12 ? std::string(units::rain_unit()) : std::string(units::rain_unit()) + str_sprintf_safe("  ·  %d of 12 months recorded", known));
    set_figure(ui, 2, "WETTEST MONTH", wettest >= 0 ? str_sprintf_safe("%.1f", hi) : std::string("--"),
               wettest >= 0 ? std::string(units::rain_unit()) + "  ·  " + mn[month_of(wettest)] : std::string(""));
    return;
  }

  // ---- 24-hour charts: 144 ten-minute bins -------------------------------
  const int n = MAX_BARS, step_s = (int) ((end - start) / n);
  Agg agg = kind == RATE ? MAX : (kind == RAIN_TODAY ? LAST : AVG);
  std::vector<float> v = bin(a, start, step_s, n, agg, now);
  std::vector<float> g;
  if (kind == WIND)
    g = bin(secondary(), start, step_s, n, MAX, now);

  float lo = INFINITY, hi = -INFINITY;
  int lo_i = -1, hi_i = -1, last_i = -1;
  for (int k = 0; k < n; k++) {
    if (std::isnan(v[k])) continue;
    if (v[k] < lo) { lo = v[k]; lo_i = k; }
    if (v[k] >= hi) { hi = v[k]; hi_i = k; }
    last_i = k;
  }
  float ghi = hi;
  for (float x : g)
    if (!std::isnan(x)) ghi = std::max(ghi, x);
  if (last_i < 0) {
    message(ui, "No history yet for this period");
    return;
  }

  bool from_zero = kind != TEMP && kind != PRESSURE;
  float min_span = kind == TEMP ? (units::choice().fahrenheit ? 7.0f : 4.0f)
                   : kind == PRESSURE ? units::press(4.0f)
                   : kind == HUM ? 20.0f
                   : kind == WIND ? units::wind(10.0f) : units::rain(2.0f);
  float y0, ys;
  nice_axis(lo, ghi, from_zero, min_span, y0, ys);
  if (kind == HUM && y0 + 3 * ys > 100) y0 = 100 - 3 * ys;
  float ytop = y0 + 3 * ys;
  auto ypix = [&](float x) { return (float) PLOT_H - PLOT_H * (x - y0) / (ytop - y0); };

  for (int k = 0; k < 4; k++) {
    int y = PLOT_Y + PLOT_H - (int) lroundf(PLOT_H * k / 3.0f);
    lv_obj_set_pos(o.grid[k], PLOT_X, y);
    lv_obj_remove_flag(o.grid[k], LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(o.ylab[k], axis_fmt(kind, y0 + k * ys, ys).c_str());
    lv_obj_align_to(o.ylab[k], o.grid[k], LV_ALIGN_OUT_LEFT_MID, -12, 0);
    lv_obj_remove_flag(o.ylab[k], LV_OBJ_FLAG_HIDDEN);
  }

  // x axis: every 6 hours
  for (int k = 0; k <= 4; k++) {
    time_t t = start + (end - start) * k / 4;
    std::string s = (kind != RAIN_TODAY && k == 4) ? "Now" : hhmm(t);
    lv_label_set_text(o.xlab[k], s.c_str());
    lv_obj_set_pos(o.xlab[k], 0, 0);
    lv_obj_update_layout(o.xlab[k]);
    int x = PLOT_X + PLOT_W * k / 4 - lv_obj_get_width(o.xlab[k]) / 2;
    if (k == 0) x = PLOT_X;
    if (k == 4) x = PLOT_X + PLOT_W - lv_obj_get_width(o.xlab[k]);
    lv_obj_set_pos(o.xlab[k], x, PLOT_Y + PLOT_H + 14);
    lv_obj_remove_flag(o.xlab[k], LV_OBJ_FLAG_HIDDEN);
  }

  // Bars: the fill under the line (soft gradient), or the bars themselves
  const bool bars_only = kind == RATE;
  for (int k = 0; k < n; k++) {
    if (std::isnan(v[k])) continue;
    int x0 = PLOT_W * k / n, x1 = PLOT_W * (k + 1) / n;
    int top = (int) lroundf(ypix(v[k]));
    int h = PLOT_H - top;
    if (h <= 0 && !bars_only) continue;
    lv_obj_t *b = o.bars[k];
    if (bars_only) {
      if (v[k] <= 0) continue;
      h = std::max(h, 2);
      lv_obj_set_pos(b, PLOT_X + x0 + 1, PLOT_Y + PLOT_H - h);
      lv_obj_set_size(b, std::max(1, x1 - x0 - 1), h);
      lv_obj_set_style_radius(b, 2, 0);
      lv_obj_set_style_bg_color(b, lv_color_hex(col), 0);
      lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
      lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_NONE, 0);
    } else {
      lv_obj_set_pos(b, PLOT_X + x0, PLOT_Y + top);
      lv_obj_set_size(b, x1 - x0, h);
      lv_obj_set_style_radius(b, 0, 0);
      lv_obj_set_style_bg_color(b, lv_color_hex(col), 0);
      lv_obj_set_style_bg_grad_color(b, lv_color_hex(col), 0);
      lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
      lv_obj_set_style_bg_main_opa(b, 90, 0);
      lv_obj_set_style_bg_grad_opa(b, 0, 0);
      lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    }
    lv_obj_remove_flag(b, LV_OBJ_FLAG_HIDDEN);
  }

  // Line through the bin centres
  if (!bars_only) {
    int np = 0;
    for (int k = 0; k <= last_i; k++) {
      if (std::isnan(v[k])) continue;
      o.pts1[np].x = PLOT_W * k / n + PLOT_W / (2 * n);
      o.pts1[np].y = ypix(v[k]);
      np++;
    }
    lv_line_set_points(o.line1, o.pts1, np);
    lv_obj_set_style_line_width(o.line1, 4, 0);
    lv_obj_set_style_line_color(o.line1, lv_color_hex(col), 0);
    lv_obj_remove_flag(o.line1, LV_OBJ_FLAG_HIDDEN);
    if (np) {
      lv_obj_set_style_bg_color(o.now_dot, lv_color_hex(col), 0);
      lv_obj_set_pos(o.now_dot, PLOT_X + (int) o.pts1[np - 1].x - 6, PLOT_Y + (int) o.pts1[np - 1].y - 6);
      lv_obj_remove_flag(o.now_dot, LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (kind == WIND && !g.empty()) {
    int np = 0;
    for (int k = 0; k <= last_i; k++) {
      if (std::isnan(g[k])) continue;
      o.pts2[np].x = PLOT_W * k / n + PLOT_W / (2 * n);
      o.pts2[np].y = ypix(g[k]);
      np++;
    }
    lv_line_set_points(o.line2, o.pts2, np);
    lv_obj_set_style_line_width(o.line2, 2, 0);
    lv_obj_set_style_line_color(o.line2, lv_color_hex(0xF8FAFC), 0);
    lv_obj_set_style_line_opa(o.line2, 150, 0);
    lv_obj_set_style_line_dash_width(o.line2, 6, 0);
    lv_obj_set_style_line_dash_gap(o.line2, 5, 0);
    lv_obj_remove_flag(o.line2, LV_OBJ_FLAG_HIDDEN);
  }

  // Headline figures
  auto at = [&](int k) { return hhmm(start + (time_t) k * step_s + step_s / 2); };
  switch (kind) {
    case TEMP:
    case HUM:
      set_figure(ui, 0, "NOW", fmt(kind, v[last_i]), "");
      set_figure(ui, 1, "24H LOW", fmt(kind, lo), "at " + at(lo_i));
      set_figure(ui, 2, "24H HIGH", fmt(kind, hi), "at " + at(hi_i));
      break;
    case PRESSURE: {
      int k3 = last_i - 18;  // 3 hours earlier (10-minute bins)
      float d3 = (k3 >= 0 && !std::isnan(v[k3])) ? v[last_i] - v[k3] : NAN;
      const bool hg = units::choice().inhg;
      set_figure(ui, 0, "NOW", fmt(kind, v[last_i]), units::press_unit());
      set_figure(ui, 1, "3-HOUR CHANGE", std::isnan(d3) ? std::string("--") : str_sprintf_safe(hg ? "%+.2f" : "%+.1f", d3), units::press_unit());
      set_figure(ui, 2, "24H RANGE", hg ? str_sprintf_safe("%.2f", lo) + "-" + str_sprintf_safe("%.2f", hi) : str_sprintf_safe("%.0f-%.0f", lo, hi), units::press_unit());
      break;
    }
    case WIND: {
      float gmax = NAN;
      int gi = -1;
      for (int k = 0; k < (int) g.size(); k++)
        if (!std::isnan(g[k]) && (std::isnan(gmax) || g[k] > gmax)) { gmax = g[k]; gi = k; }
      set_figure(ui, 0, "NOW (1-MIN AVG)", fmt(kind, v[last_i]), units::wind_unit());
      set_figure(ui, 1, "HIGHEST AVERAGE", fmt(kind, hi), std::string(units::wind_unit()) + " at " + at(hi_i));
      if (gi >= 0)
        set_figure(ui, 2, "STRONGEST GUST", fmt(kind, gmax), std::string(units::wind_unit()) + " at " + at(gi));
      else
        set_figure(ui, 2, "", "", "");
      break;
    }
    case RATE: {
      int wet = 0;
      for (float x : v) if (!std::isnan(x) && x > 0) wet++;
      set_figure(ui, 0, "NOW", fmt(kind, v[last_i]), units::rate_unit());
      set_figure(ui, 1, "PEAK", fmt(kind, hi), hi > 0 ? std::string(units::rate_unit()) + " at " + at(hi_i) : std::string(units::rate_unit()));
      set_figure(ui, 2, "TIME RAINING", wet >= 6 ? str_sprintf_safe("%.1f", wet / 6.0f) : str_sprintf_safe("%d", wet * 10),
                 wet >= 6 ? "hours" : "minutes");
      break;
    }
    case RAIN_TODAY: {
      int first = -1;
      for (int k = 0; k <= last_i; k++)
        if (!std::isnan(v[k]) && v[k] > 0) { first = k; break; }
      set_figure(ui, 0, "SINCE MIDNIGHT", fmt(kind, v[last_i]), units::rain_unit());
      set_figure(ui, 1, "STARTED", first >= 0 ? at(first) : std::string("--"), first >= 0 ? "first tip today" : "no rain yet");
      float last3 = v[last_i] - (last_i >= 18 && !std::isnan(v[last_i - 18]) ? v[last_i - 18] : 0);
      set_figure(ui, 2, "LAST 3 HOURS", fmt(kind, last3), units::rain_unit());
      break;
    }
  }
}

}  // namespace wchart
