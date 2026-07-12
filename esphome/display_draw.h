// Rysowanie dashboardu labrax-display (ST7789 320x240, orientacja pozioma).
// Styl: ciemny high-tech HUD — ramki z akcentowanymi narozami, segmentowane paski,
// sparkline historii CPU. Dolaczane przez `esphome: includes:`.
//
// Hosty wykrywane dynamicznie: subskrypcja wildcard `sysmon/+/state` (patrz on_boot
// w YAML) -> store_payload() -> rejestr hosts(). Uklad ekranu glownego dostosowuje
// sie do liczby hostow (1 / 2 / siatka 2x2), strony szczegolowe generowane per host.
// Uwaga: domyslny zestaw glifow fontow nie ma polskich diakrytykow — teksty bez nich.
#pragma once

#include "esphome.h"
#include <ArduinoJson.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace labrax {

using esphome::Color;
using esphome::display::Display;
using esphome::display::TextAlign;
using Font = esphome::font::Font;

// ---------------------------------------------------------------- paleta i marginesy
// Wartosci nadpisywane przy starcie z esphome/theme.yaml (on_boot w YAML);
// ponizsze defaulty to fallback, gdyby ktos usunal blok motywu.
inline Color COL_BG(0, 0, 0);
inline Color COL_TEXT(235, 240, 242);
inline Color COL_MUTED(120, 135, 140);
inline Color COL_ACCENT(0, 229, 255);
inline Color COL_FRAME(0, 74, 88);
inline Color COL_GREEN(0, 230, 118);   // stan OK (nazwa historyczna)
inline Color COL_YELLOW(255, 196, 0);  // ostrzezenie
inline Color COL_RED(255, 61, 61);     // stan krytyczny
inline Color COL_BAR_BG(24, 32, 36);
// kolory tozsamosciowe metryk: ikony oraz wypelnienie paskow/sparkline w stanie
// OK (patrz status_color() nizej) — przekroczenie progu warn/crit nadal nadpisuje
// na uniwersalny COL_YELLOW/COL_RED, wiec alarm wyglada tak samo dla kazdej metryki
inline Color COL_CPU(255, 138, 61);
inline Color COL_RAM(140, 111, 255);
inline Color COL_DISK(46, 230, 214);
inline Color COL_TEMP(217, 70, 239);
inline Color COL_WIFI(92, 200, 255);
inline Color COL_TIME(185, 166, 255);

inline void set_theme(uint32_t bg, uint32_t text, uint32_t muted, uint32_t accent,
                      uint32_t frame, uint32_t ok, uint32_t warn, uint32_t crit,
                      uint32_t bar_bg, uint32_t cpu, uint32_t ram, uint32_t disk,
                      uint32_t temp, uint32_t wifi, uint32_t time_) {
  COL_BG = Color(bg); COL_TEXT = Color(text); COL_MUTED = Color(muted);
  COL_ACCENT = Color(accent); COL_FRAME = Color(frame); COL_GREEN = Color(ok);
  COL_YELLOW = Color(warn); COL_RED = Color(crit); COL_BAR_BG = Color(bar_bg);
  COL_CPU = Color(cpu); COL_RAM = Color(ram); COL_DISK = Color(disk);
  COL_TEMP = Color(temp); COL_WIFI = Color(wifi); COL_TIME = Color(time_);
}

static const int L = 10;   // lewy margines — bezel zaslania skrajne piksele
static const int R = 316;  // prawa krawedz rysowania

// Material Symbols Outlined (UTF-8; kody zgodne z lista glyphs w YAML)
static const char *ICON_CPU = "\xEE\xA7\xA4";      // speed
static const char *ICON_RAM = "\xEE\x8C\xA2";      // memory
static const char *ICON_DISK = "\xEE\x87\x9B";     // storage
static const char *ICON_TEMP = "\xEE\x87\xBF";     // thermostat
static const char *ICON_WIFI = "\xEE\x98\xBE";     // wifi
static const char *ICON_CLOCK = "\xEE\xA2\xB5";    // schedule
static const char *ICON_HOST = "\xEE\xA1\xB1";     // dns

struct Ui {
  Font *big, *mid, *small_, *title, *icons, *tiny;
};

// ---------------------------------------------------------------- dane hosta

struct DiskUsage {
  std::string label;
  float pct{NAN}, free_gb{NAN};
};

struct DriveTemp {
  std::string label;
  float temp{NAN};
  bool primary{false};  // odczyt "composite"/temp1 — preferowany przy wielu czujnikach dysku
};

struct HostData {
  bool valid{false};
  float cpu{NAN}, ram{NAN}, ram_used{NAN}, ram_total{NAN}, cpu_temp{NAN};
  float load1{NAN}, load5{NAN}, load15{NAN}, uptime_days{NAN}, board_temp{NAN};
  std::vector<DiskUsage> disks;
  std::vector<DriveTemp> drive_temps;
};

inline bool starts_with(const std::string &s, const char *pre) { return s.rfind(pre, 0) == 0; }
inline bool ends_with(const std::string &s, const std::string &suf) {
  return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

// skraca etykiety dysku, ktore nie zmiescily sie w kolumnie strony DYSKI (np.
// nvme bez czlonu nvmeXnY w kluczu payloadu spada do surowego modelu, patrz
// drive_label() nizej) — samo d.label (uzywane do dopasowania/scalania
// czujnikow) zostaje niezmienione, tniemy tylko to co idzie na ekran
inline std::string clip_label(const std::string &s, size_t max_len) {
  if (s.size() <= max_len) return s;
  return s.substr(0, max_len - 1) + "~";
}

// temp_drivetemp_wdc_wd20efrx_sda_temp1 -> "sda"; temp_nvme_..._nvme0n1_temp1 -> "nvme0n1"
inline std::string drive_label(const std::string &key) {
  std::vector<std::string> tok;
  size_t start = 0;
  for (size_t i = 0; i <= key.size(); i++) {
    if (i == key.size() || key[i] == '_') {
      if (i > start) tok.emplace_back(key.substr(start, i - start));
      start = i + 1;
    }
  }
  for (const auto &t : tok)
    if (t.size() == 3 && t[0] == 's' && t[1] == 'd') return t;
  for (const auto &t : tok)
    if (t.size() > 4 && starts_with(t, "nvme")) return t;
  return tok.size() > 2 ? tok[2] : key;  // fallback: pierwszy czlon modelu
}

inline HostData parse_host(const std::string &raw) {
  HostData h;
  if (raw.empty()) return h;
  DynamicJsonDocument doc(4096);
  if (deserializeJson(doc, raw) != DeserializationError::Ok) return h;
  h.valid = true;

  auto num = [&](const char *key) -> float {
    auto v = doc[key];
    return v.is<float>() ? v.as<float>() : NAN;
  };
  h.cpu = num("cpu_percent");
  h.ram = num("ram_percent");
  h.ram_used = num("ram_used_gb");
  h.ram_total = num("ram_total_gb");
  h.cpu_temp = num("cpu_temp");
  h.load1 = num("load_1");
  h.load5 = num("load_5");
  h.load15 = num("load_15");
  h.uptime_days = num("uptime_days");

  for (JsonPairConst kv : doc.as<JsonObjectConst>()) {
    std::string key = kv.key().c_str();
    if (!kv.value().is<float>()) continue;
    float val = kv.value().as<float>();

    if (starts_with(key, "disk_") && ends_with(key, "_percent")) {
      DiskUsage d;
      d.label = key.substr(5, key.size() - 5 - 8);
      d.pct = val;
      std::string free_key = "disk_" + d.label + "_free_gb";
      auto fv = doc[free_key.c_str()];
      if (fv.is<float>()) d.free_gb = fv.as<float>();
      h.disks.push_back(std::move(d));
    } else if (starts_with(key, "temp_drivetemp_") || starts_with(key, "temp_smart_") ||
               starts_with(key, "temp_nvme_")) {
      // NVMe wystawia kilka czujnikow (Composite + Sensor 1/2) — jeden wpis na
      // urzadzenie, preferuj Composite (drivetemp ma tylko temp1)
      std::string lbl = drive_label(key.substr(5));
      bool primary = key.find("composite") != std::string::npos || ends_with(key, "_temp1");
      auto e = std::find_if(h.drive_temps.begin(), h.drive_temps.end(),
                            [&](const DriveTemp &t) { return t.label == lbl; });
      if (e == h.drive_temps.end()) h.drive_temps.push_back({lbl, val, primary});
      else if (primary && !e->primary) { e->temp = val; e->primary = true; }
    } else if (starts_with(key, "temp_nct") || starts_with(key, "temp_it8")) {
      // temperatura plyty: preferuj SYSTIN, inaczej pierwszy odczyt superio
      if (std::isnan(h.board_temp) || key.find("systin") != std::string::npos)
        h.board_temp = val;
    }
  }
  std::sort(h.drive_temps.begin(), h.drive_temps.end(),
            [](const DriveTemp &a, const DriveTemp &b) { return a.label < b.label; });
  return h;
}

// ---------------------------------------------------------------- rejestr hostow

struct History {
  static constexpr int N = 48;  // 48 probek x ~15 s = ~12 min
  float v[N];
  int start{0}, count{0};
  void push(float x) {
    if (count < N) v[(start + count++) % N] = x;
    else { v[start] = x; start = (start + 1) % N; }
  }
  float at(int k) const { return v[(start + k) % N]; }
};

struct HostSlot {
  std::string name;
  HostData data;
  History hist;
  uint32_t last_rx{0};
};

inline std::vector<HostSlot> &hosts() {
  static std::vector<HostSlot> v;
  return v;
}

// callback subskrypcji sysmon/+/state — parsuje payload i aktualizuje rejestr
inline void store_payload(const std::string &topic, const std::string &payload) {
  size_t a = topic.find('/'), b = topic.rfind('/');
  if (a == std::string::npos || b <= a + 1) return;
  std::string name = topic.substr(a + 1, b - a - 1);

  auto &v = hosts();
  auto it = std::find_if(v.begin(), v.end(), [&](const HostSlot &h) { return h.name == name; });
  if (it == v.end()) {
    if (v.size() >= 8) return;  // sanity cap
    v.push_back(HostSlot{name});
    std::sort(v.begin(), v.end(),
              [](const HostSlot &x, const HostSlot &y) { return x.name < y.name; });
    it = std::find_if(v.begin(), v.end(), [&](const HostSlot &h) { return h.name == name; });
  }
  it->data = parse_host(payload);
  it->last_rx = millis();  // uwaga: main.cpp podmienia millis() makrem na esphome::millis()
  if (!std::isnan(it->data.cpu)) it->hist.push(it->data.cpu);
}

inline int age_s(const HostSlot &h) {
  return h.last_rx ? (int) ((millis() - h.last_rx) / 1000) : -1;
}
inline bool is_fresh(int age) { return age >= 0 && age < 60; }

// ---------------------------------------------------------------- progi i formatery

// stan OK zwraca kolor tozsamosciowy metryki (base) zamiast wspolnego COL_GREEN;
// przekroczenie progu warn/crit nadal nadpisuje na uniwersalny COL_YELLOW/COL_RED
inline Color status_color(float v, float warn, float crit, Color base) {
  if (std::isnan(v)) return COL_MUTED;
  return v > crit ? COL_RED : v > warn ? COL_YELLOW : base;
}
inline Color cpu_pct_color(float v) { return status_color(v, 70, 85, COL_CPU); }
inline Color ram_pct_color(float v) { return status_color(v, 70, 85, COL_RAM); }
inline Color disk_pct_color(float v) { return status_color(v, 70, 85, COL_DISK); }
inline Color cpu_temp_color(float t) { return status_color(t, 60, 75, COL_TEMP); }
inline Color hdd_temp_color(float t) { return status_color(t, 45, 50, COL_TEMP); }
inline Color wifi_color(float dbm) {
  if (std::isnan(dbm)) return COL_MUTED;
  return dbm > -67 ? COL_WIFI : dbm > -75 ? COL_YELLOW : COL_RED;
}

inline void fmt_pct(char *buf, size_t n, float v) {
  if (std::isnan(v)) snprintf(buf, n, "--");
  else snprintf(buf, n, "%.0f%%", v);
}
inline void fmt_temp(char *buf, size_t n, float v) {
  if (std::isnan(v)) snprintf(buf, n, "--");
  else snprintf(buf, n, "%.0f\xC2\xB0""C", v);
}
inline void fmt_uptime_days(char *buf, size_t n, float days) {
  if (std::isnan(days)) { snprintf(buf, n, "--"); return; }
  int d = (int) days;
  int hrs = (int) ((days - d) * 24);
  if (d > 0) snprintf(buf, n, "%dd %dh", d, hrs);
  else snprintf(buf, n, "%dh %dm", hrs, (int) (((days - d) * 24 - hrs) * 60));
}
inline void fmt_age(char *buf, size_t n, int age) {
  if (age < 0) snprintf(buf, n, "--");
  else if (age < 120) snprintf(buf, n, "%d s", age);
  else snprintf(buf, n, "%d min", age / 60);
}

inline std::string upname(const std::string &s) {
  std::string r = s;
  std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) { return std::toupper(c); });
  return r;
}

// ---------------------------------------------------------------- klocki HUD

inline Color dim_color(Color c, float factor) {
  return Color((uint8_t) (c.r * factor), (uint8_t) (c.g * factor), (uint8_t) (c.b * factor));
}

// naroza z poswiata: pod ostrym akcentem (12x2/2x12) wieksza, przyciemniona
// warstwa tego samego koloru (16x4/4x16, wystaje 1-2px poza jasny rdzen) —
// wyswietlacz nie ma alpha-blendingu, wiec to plaska warstwa udajaca
// miekkie rozmycie ("poor man's glow"), nie prawdziwy gradient
inline void hud_frame(Display &it, int x, int y, int w, int h) {
  it.rectangle(x, y, w, h, COL_FRAME);
  Color glow = dim_color(COL_ACCENT, 0.35f);

  it.filled_rectangle(x - 2, y - 1, 16, 4, glow);
  it.filled_rectangle(x - 1, y - 2, 4, 16, glow);
  it.filled_rectangle(x, y, 12, 2, COL_ACCENT);
  it.filled_rectangle(x, y, 2, 12, COL_ACCENT);

  it.filled_rectangle(x + w - 14, y - 1, 16, 4, glow);
  it.filled_rectangle(x + w - 3, y - 2, 4, 16, glow);
  it.filled_rectangle(x + w - 12, y, 12, 2, COL_ACCENT);
  it.filled_rectangle(x + w - 2, y, 2, 12, COL_ACCENT);

  it.filled_rectangle(x - 2, y + h - 3, 16, 4, glow);
  it.filled_rectangle(x - 1, y + h - 14, 4, 16, glow);
  it.filled_rectangle(x, y + h - 2, 12, 2, COL_ACCENT);
  it.filled_rectangle(x, y + h - 12, 2, 12, COL_ACCENT);

  it.filled_rectangle(x + w - 14, y + h - 3, 16, 4, glow);
  it.filled_rectangle(x + w - 3, y + h - 14, 4, 16, glow);
  it.filled_rectangle(x + w - 12, y + h - 2, 12, 2, COL_ACCENT);
  it.filled_rectangle(x + w - 2, y + h - 12, 2, 12, COL_ACCENT);
}

inline void draw_seg_bar(Display &it, int x, int y, int w, int h, float pct, Color col) {
  const int seg = 6, gap = 3;
  int count = (w + gap) / (seg + gap);
  int filled = std::isnan(pct)
                   ? 0
                   : (int) std::lround(count * std::min(std::max(pct, 0.0f), 100.0f) / 100.0f);
  for (int i = 0; i < count; i++)
    it.filled_rectangle(x + i * (seg + gap), y, seg, h, i < filled ? col : COL_BAR_BG);
}

inline void draw_sparkline(Display &it, int x, int y, int w, int h, const History &hs, Color col) {
  it.filled_rectangle(x, y + h - 1, w, 1, COL_BAR_BG);  // linia bazowa
  if (hs.count < 2) return;
  int offset = History::N - hs.count;  // wyrownanie do prawej: najnowsze przy krawedzi
  auto px = [&](int pos) { return x + (w - 1) * pos / (History::N - 1); };
  auto py = [&](float v) {
    return y + (h - 1) - (int) ((h - 1) * std::min(std::max(v, 0.0f), 100.0f) / 100.0f);
  };
  for (int k = 1; k < hs.count; k++)
    it.line(px(offset + k - 1), py(hs.at(k - 1)), px(offset + k), py(hs.at(k)), col);
}

inline void draw_fresh_dot(Display &it, int x, int y, int age) {
  bool fresh = is_fresh(age);
  // poswiata tylko przy swiezych danych — zolony/przygaszony punkt bez glow
  // nie powinien sugerowac "zywego" hosta
  if (fresh) it.filled_circle(x, y, 7, dim_color(COL_GREEN, 0.3f));
  it.filled_circle(x, y, 3, fresh ? COL_GREEN : COL_MUTED);
  it.circle(x, y, 5, fresh ? COL_FRAME : COL_BAR_BG);
}

// piersciennik N kropek, jedna aktywna kropka przesuwa sie o 1 pozycje na
// sekunde (tyle ile trwa jeden cykl odswiezania ekranu — komponent aktualizuje
// sie raz na sekunde, wiec to naturalne tempo animacji, nie plynne 60fps)
inline void draw_spinner(Display &it, int cx, int cy, int radius, int n, Color active_col,
                         Color dim_col) {
  const float pi = 3.14159265f;
  int phase = (int) (millis() / 1000) % n;
  for (int i = 0; i < n; i++) {
    float angle = 2.0f * pi * i / n - pi / 2.0f;
    int x = cx + (int) (radius * cosf(angle));
    int y = cy + (int) (radius * sinf(angle));
    it.filled_circle(x, y, i == phase ? 4 : 2, i == phase ? active_col : dim_col);
  }
}

inline void draw_header(Display &it, const Ui &ui, const char *title) {
  it.filled_rectangle(L - 4, 4, 4, 16, COL_ACCENT);
  it.print(L + 8, 12, ui.title, COL_TEXT, TextAlign::CENTER_LEFT, title);
  it.filled_rectangle(L - 4, 24, R - L + 4, 1, COL_FRAME);
  it.filled_rectangle(L - 4, 24, 90, 2, COL_ACCENT);
}

inline void draw_page_dots(Display &it, int page, int total, bool locked) {
  int x0 = 160 - (total * 12 - 6) / 2;
  for (int i = 0; i < total; i++) {
    if (i == page) it.filled_rectangle(x0 + i * 12, 230, 8, 3, COL_ACCENT);
    else it.filled_rectangle(x0 + i * 12 + 2, 231, 4, 1, COL_MUTED);
  }
  if (locked) {  // symbol pauzy: rotacja wylaczona (strona przypieta)
    it.filled_rectangle(x0 + total * 12 + 6, 228, 2, 7, COL_YELLOW);
    it.filled_rectangle(x0 + total * 12 + 10, 228, 2, 7, COL_YELLOW);
  }
}

inline void tile(Display &it, const Ui &ui, int x, int y, const char *icon, Color icon_col,
                 const char *label, const char *value, Color vcol = COL_TEXT,
                 const char *sub = nullptr) {
  hud_frame(it, x, y, 148, 80);
  it.print(x + 134, y + 16, ui.icons, icon_col, TextAlign::CENTER, icon);
  it.print(x + 10, y + 15, ui.small_, COL_MUTED, TextAlign::CENTER_LEFT, label);
  it.print(x + 10, y + 42, ui.mid, vcol, TextAlign::CENTER_LEFT, value);
  if (sub != nullptr)
    it.print(x + 10, y + 65, ui.small_, COL_MUTED, TextAlign::CENTER_LEFT, sub);
}

inline void bottom_strip(Display &it, const Ui &ui, const char *icon, Color icon_col,
                         const char *label, const char *value, Color vcol = COL_TEXT) {
  it.filled_rectangle(L - 4, 202, R - L + 4, 1, COL_FRAME);
  it.print(L + 2, 214, ui.icons, icon_col, TextAlign::CENTER_LEFT, icon);
  it.print(L + 34, 214, ui.small_, COL_MUTED, TextAlign::CENTER_LEFT, label);
  it.print(R - 4, 214, ui.mid, vcol, TextAlign::CENTER_RIGHT, value);
}

// ---------------------------------------------------------------- panele hosta

// panel polowkowy/pelny (uklad 1-2 hostow): hero temp + segbary + sparkline
inline void draw_host_panel(Display &it, const Ui &ui, int x, int w, const HostSlot &h) {
  const int y = 32, hh = 172;
  int age = age_s(h);
  hud_frame(it, x, y, w, hh);
  it.print(x + 8, 44, ui.small_, COL_ACCENT, TextAlign::CENTER_LEFT, h.name.c_str());
  draw_fresh_dot(it, x + w - 12, 44, age);

  if (!h.data.valid || !is_fresh(age)) {
    it.print(x + w / 2, 122, ui.mid, COL_MUTED, TextAlign::CENTER, "BRAK DANYCH");
    return;
  }

  char buf[32];
  const auto &d = h.data;

  // cyfry i jednostka osobno (nie jeden string w font_big) — przy 150px panelu
  // (2 hosty) gwarantuje zmieszczenie sie nawet dla "-12"/"100" bez zgadywania
  // szerokosci calego "100 stC" na oko
  snprintf(buf, sizeof buf, std::isnan(d.cpu_temp) ? "--" : "%.0f", d.cpu_temp);
  int tx1, ty1, tw, th;
  it.get_text_bounds(0, 0, buf, ui.big, TextAlign::CENTER, &tx1, &ty1, &tw, &th);
  Color tcol = cpu_temp_color(d.cpu_temp);
  int cx = x + w / 2, cy = 72;
  it.print(cx, cy, ui.big, tcol, TextAlign::CENTER, buf);
  it.print(cx + tw / 2 + 3, cy - 16, ui.small_, tcol, TextAlign::TOP_LEFT, "\xC2\xB0" "C");

  it.print(x + 8, 104, ui.small_, COL_MUTED, TextAlign::CENTER_LEFT, "CPU");
  fmt_pct(buf, sizeof buf, d.cpu);
  it.print(x + w - 8, 104, ui.small_, cpu_pct_color(d.cpu), TextAlign::CENTER_RIGHT, buf);
  draw_seg_bar(it, x + 8, 112, w - 16, 7, d.cpu, cpu_pct_color(d.cpu));

  // przy szerokim panelu (1 host) dopisz GB obok %, skracajac pasek RAM o tyle,
  // zeby zrobic miejsce — przy 2 hostach (w=150) za malo miejsca, zostaje jak bylo
  bool wide = w >= 260;
  it.print(x + 8, 134, ui.small_, COL_MUTED, TextAlign::CENTER_LEFT, "RAM");
  fmt_pct(buf, sizeof buf, d.ram);
  it.print(x + w - 8, 134, ui.small_, ram_pct_color(d.ram), TextAlign::CENTER_RIGHT, buf);
  if (wide && !std::isnan(d.ram_used)) {
    char gb[16];
    snprintf(gb, sizeof gb, "%.0f/%.0fG", d.ram_used, d.ram_total);
    it.print(x + w - 41, 134, ui.small_, COL_MUTED, TextAlign::CENTER_RIGHT, gb);
    draw_seg_bar(it, x + 8, 142, w - 8 - 87 - 8, 7, d.ram, ram_pct_color(d.ram));
  } else {
    draw_seg_bar(it, x + 8, 142, w - 16, 7, d.ram, ram_pct_color(d.ram));
  }

  draw_sparkline(it, x + 8, 158, w - 16, 38, h.hist, COL_CPU);
}

// panel kompaktowy (siatka 2x2 przy 3-4 hostach)
inline void draw_host_panel_sm(Display &it, const Ui &ui, int x, int y, const HostSlot &h) {
  const int w = 150, hh = 84;
  int age = age_s(h);
  hud_frame(it, x, y, w, hh);
  it.print(x + 8, y + 12, ui.small_, COL_ACCENT, TextAlign::CENTER_LEFT, h.name.c_str());
  draw_fresh_dot(it, x + w - 12, y + 12, age);

  if (!h.data.valid || !is_fresh(age)) {
    it.print(x + w / 2, y + 50, ui.small_, COL_MUTED, TextAlign::CENTER, "BRAK DANYCH");
    return;
  }

  char buf[32];
  const auto &d = h.data;

  // hero-temperatura ma teraz wlasny wiersz (wczesniej dzielila go z paskiem
  // CPU i nachodzila na niego — pasek rysowany pozniej zamalowywal jej prawa
  // czesc, ~50px nachodzenia w poziomie)
  fmt_temp(buf, sizeof buf, d.cpu_temp);
  it.print(x + w / 2, y + 34, ui.mid, cpu_temp_color(d.cpu_temp), TextAlign::CENTER, buf);

  // wartosc % w tym samym wierszu co jej pasek (nie w rogu dwa wiersze nizej)
  it.print(x + 8, y + 54, ui.small_, COL_MUTED, TextAlign::CENTER_LEFT, "CPU");
  draw_seg_bar(it, x + 36, y + 50, 68, 7, d.cpu, cpu_pct_color(d.cpu));
  fmt_pct(buf, sizeof buf, d.cpu);
  it.print(x + w - 8, y + 54, ui.small_, cpu_pct_color(d.cpu), TextAlign::CENTER_RIGHT, buf);

  it.print(x + 8, y + 71, ui.small_, COL_MUTED, TextAlign::CENTER_LEFT, "RAM");
  draw_seg_bar(it, x + 36, y + 67, 68, 7, d.ram, ram_pct_color(d.ram));
  fmt_pct(buf, sizeof buf, d.ram);
  it.print(x + w - 8, y + 71, ui.small_, ram_pct_color(d.ram), TextAlign::CENTER_RIGHT, buf);
}

// ---------------------------------------------------------------- strony

// ekran rozruchu, dopoki WiFi sie nie polaczy — zastepuje caly normalny cykl
// stron (patrz draw_page())
inline void draw_boot(Display &it, const Ui &ui) {
  draw_header(it, ui, "HOMESERVER");
  draw_spinner(it, 160, 100, 26, 8, COL_ACCENT, dim_color(COL_ACCENT, 0.3f));
  char msg[24];
  snprintf(msg, sizeof msg, "LACZENIE Z WIFI%.*s", (int) (millis() / 1000) % 4, "...");
  it.print(160, 150, ui.small_, COL_MUTED, TextAlign::CENTER, msg);
}

inline void draw_main(Display &it, const Ui &ui) {
  draw_header(it, ui, "HOMESERVER");
  const auto &v = hosts();
  int n = (int) v.size();
  if (n == 0) {
    draw_spinner(it, 160, 90, 20, 8, COL_ACCENT, dim_color(COL_ACCENT, 0.3f));
    it.print(160, 132, ui.mid, COL_MUTED, TextAlign::CENTER, "CZEKAM NA DANE...");
    it.print(160, 160, ui.small_, COL_MUTED, TextAlign::CENTER, "sysmon/+/state");
    return;
  }
  if (n == 1) {
    draw_host_panel(it, ui, L, R - L, v[0]);
  } else if (n == 2) {
    draw_host_panel(it, ui, L, 150, v[0]);
    draw_host_panel(it, ui, 166, 150, v[1]);
  } else {  // 3-4 hosty: siatka 2x2 (wiecej niz 4 -> pierwsze 4 alfabetycznie)
    for (int i = 0; i < std::min(n, 4); i++)
      draw_host_panel_sm(it, ui, i % 2 ? 166 : L, i < 2 ? 32 : 122, v[i]);
  }
}

// wspolna plansza dla nieswiezych danych (spojnosc z panelem na ekranie glownym)
inline bool draw_stale_screen(Display &it, const Ui &ui, const HostSlot &h) {
  int age = age_s(h);
  if (h.data.valid && is_fresh(age)) return false;
  it.print(160, 110, ui.mid, COL_MUTED, TextAlign::CENTER, "BRAK DANYCH");
  char v[24];
  fmt_age(v, sizeof v, age);
  it.print(160, 140, ui.small_, COL_MUTED, TextAlign::CENTER,
           age < 0 ? "host jeszcze nie nadal" : ("ostatnie dane: " + std::string(v)).c_str());
  return true;
}

// polaczone "szczegoly + dyski" jednego hosta (dawniej dwie osobne strony).
// 0 dyskow -> stary uklad 2x2 tile() (pelne sub-teksty: 5m/15m loadavg, GB RAM,
// wolne GB); >=1 dysk -> skrocony pasek podsumowania (LOAD/UPTIME/RAM/DYSK bez
// sub-tekstow, mniejszy font) + lista wszystkich zglaszanych dyskow (do 5,
// wyrownana pionowo do srodka ramki, gdy dyskow jest mniej niz 5)
inline void draw_host_combined(Display &it, const Ui &ui, const HostSlot &h) {
  draw_header(it, ui, upname(h.name).c_str());
  draw_fresh_dot(it, R - 10, 12, age_s(h));
  if (draw_stale_screen(it, ui, h)) return;
  const auto &d = h.data;
  char v[40], s[40];

  if (d.drive_temps.empty()) {
    if (std::isnan(d.load1)) { snprintf(v, sizeof v, "--"); s[0] = 0; }
    else {
      snprintf(v, sizeof v, "%.2f", d.load1);
      snprintf(s, sizeof s, "5m %.2f   15m %.2f", d.load5, d.load15);
    }
    tile(it, ui, L, 32, ICON_CPU, COL_CPU, "LOAD", v, COL_TEXT, s[0] ? s : nullptr);

    fmt_uptime_days(v, sizeof v, d.uptime_days);
    tile(it, ui, 168, 32, ICON_CLOCK, COL_TIME, "UPTIME", v);

    fmt_pct(v, sizeof v, d.ram);
    if (!std::isnan(d.ram_used)) snprintf(s, sizeof s, "%.1f / %.1f G", d.ram_used, d.ram_total);
    else s[0] = 0;
    tile(it, ui, L, 118, ICON_RAM, COL_RAM, "RAM", v, ram_pct_color(d.ram), s[0] ? s : nullptr);

    if (d.disks.empty()) {
      tile(it, ui, 168, 118, ICON_DISK, COL_DISK, "DYSK", "--");
    } else {
      const auto &dk = d.disks.back();  // na OMV ostatni = macierz (root jest pierwszy)
      fmt_pct(v, sizeof v, dk.pct);
      if (!std::isnan(dk.free_gb)) snprintf(s, sizeof s, "%.0fG wolne", dk.free_gb);
      else s[0] = 0;
      tile(it, ui, 168, 118, ICON_DISK, COL_DISK, d.disks.size() > 1 ? "MACIERZ" : "DYSK", v,
           disk_pct_color(dk.pct), s[0] ? s : nullptr);
    }

    if (!std::isnan(d.board_temp)) {
      fmt_temp(v, sizeof v, d.board_temp);
      bottom_strip(it, ui, ICON_TEMP, COL_TEMP, "plyta", v, cpu_temp_color(d.board_temp));
    }
    return;
  }

  // --- pasek podsumowania: 4 kolumny, bez sub-tekstow (za malo miejsca).
  // Ramka powiekszona z 40 do 52px (tekst wczesniej nachodzil na gorna
  // krawedz) — ikona rozciagnieta na oba wiersze etykiety/wartosci, nie
  // stloczona przy gornej krawedzi.
  hud_frame(it, L, 30, R - L, 52);
  struct Col { int x; const char *icon; Color icol; const char *label; std::string val; Color vcol; };
  fmt_pct(v, sizeof v, d.disks.empty() ? NAN : d.disks.back().pct);
  std::string dysk_v = v;
  fmt_uptime_days(v, sizeof v, d.uptime_days);
  std::string up_v = v;
  char load_v[16];
  snprintf(load_v, sizeof load_v, std::isnan(d.load1) ? "--" : "%.2f", d.load1);
  fmt_pct(v, sizeof v, d.ram);
  Col cols[4] = {
    {L,       ICON_CPU,   COL_CPU,  "LOAD", load_v, COL_TEXT},
    {L + 77,  ICON_CLOCK, COL_TIME, "UP",   up_v,   COL_TEXT},
    {L + 154, ICON_RAM,   COL_RAM,  "RAM",  v,      ram_pct_color(d.ram)},
    {L + 231, ICON_DISK,  COL_DISK, "DYSK", dysk_v,
     d.disks.empty() ? COL_MUTED : disk_pct_color(d.disks.back().pct)},
  };
  for (const auto &c : cols) {
    it.print(c.x + 4, 57, ui.icons, c.icol, TextAlign::CENTER_LEFT, c.icon);
    it.print(c.x + 30, 48, ui.small_, COL_MUTED, TextAlign::CENTER_LEFT, c.label);
    it.print(c.x + 30, 66, ui.small_, c.vcol, TextAlign::CENTER_LEFT, c.val.c_str());
  }

  // --- lista dyskow, wyrownana do gory (nie do srodka) niezaleznie od liczby
  // dyskow — obszar zmniejszony o tyle, o ile urosl pasek podsumowania wyzej
  hud_frame(it, L, 88, R - L, 138);
  int n = std::min((int) d.drive_temps.size(), 5);
  const int row_h = 26, start_y = 92;
  for (int i = 0; i < n; i++) {
    const auto &dt = d.drive_temps[i];
    int cy = start_y + i * row_h + row_h / 2;
    Color tc = hdd_temp_color(dt.temp);
    it.print(L + 4, cy, ui.icons, tc, TextAlign::CENTER_LEFT, ICON_DISK);
    it.print(L + 30, cy, ui.small_, COL_TEXT, TextAlign::CENTER_LEFT, clip_label(dt.label, 7).c_str());
    float frac = std::isnan(dt.temp) ? NAN : (dt.temp - 20.0f) / 40.0f * 100.0f;
    draw_seg_bar(it, 148, cy - 4, 86, 7, frac, tc);
    fmt_temp(v, sizeof v, dt.temp);
    it.print(R - 4, cy, ui.small_, tc, TextAlign::CENTER_RIGHT, v);
    if (i < n - 1)
      it.filled_rectangle(L, start_y + (i + 1) * row_h, R - L, 1, COL_BAR_BG);
  }
}

inline void draw_status(Display &it, const Ui &ui, float rssi_dbm, const char *ip,
                        float esp_temp_c, float esp_uptime_s, bool mqtt_connected) {
  draw_header(it, ui, "STATUS");
  char v[40];

  // --- blok gorny: TEMP/UPTIME/HEAP/MQTT, ta sama stylistyka co pasek
  // podsumowania na polaczonym ekranie hosta (4 kolumny ikona+etykieta+wartosc)
  hud_frame(it, L, 30, R - L, 52);
  struct Col { int x; const char *icon; Color icol; const char *label; std::string val; Color vcol; };

  fmt_temp(v, sizeof v, esp_temp_c);
  std::string temp_v = v;
  fmt_uptime_days(v, sizeof v, esp_uptime_s / 86400.0f);
  std::string up_v = v;
  uint32_t heap = ESP.getFreeHeap();  // Arduino API, dostepne bez dodatkowego include
  snprintf(v, sizeof v, "%uK", (unsigned) (heap / 1024));
  std::string heap_v = v;
  Color heap_col = heap < 20000 ? COL_RED : heap < 40000 ? COL_YELLOW : COL_RAM;
  Color mqtt_col = mqtt_connected ? COL_GREEN : COL_RED;

  Col cols[4] = {
    {L,       ICON_TEMP,  COL_TEMP, "TEMP", temp_v,                        cpu_temp_color(esp_temp_c)},
    {L + 77,  ICON_CLOCK, COL_TIME, "UP",   up_v,                          COL_TEXT},
    {L + 154, ICON_RAM,   heap_col, "HEAP", heap_v,                        heap_col},
    {L + 231, ICON_HOST,  mqtt_col, "MQTT", mqtt_connected ? "OK" : "BRAK", mqtt_col},
  };
  for (const auto &c : cols) {
    it.print(c.x + 4, 57, ui.icons, c.icol, TextAlign::CENTER_LEFT, c.icon);
    it.print(c.x + 30, 48, ui.small_, COL_MUTED, TextAlign::CENTER_LEFT, c.label);
    it.print(c.x + 30, 66, ui.small_, c.vcol, TextAlign::CENTER_LEFT, c.val.c_str());
  }

  // --- blok srodkowy: lista hostow, w ramce — jak lista temperatur dyskow
  // na polaczonym ekranie hosta
  hud_frame(it, L, 88, R - L, 102);
  int y = 104;
  for (const auto &h : hosts()) {
    if (y > 182) break;
    int age = age_s(h);
    draw_fresh_dot(it, L + 10, y, age);
    it.print(L + 24, y, ui.small_, COL_TEXT, TextAlign::CENTER_LEFT, h.name.c_str());
    fmt_age(v, sizeof v, age);
    it.print(R - 8, y, ui.small_, is_fresh(age) ? COL_MUTED : COL_RED, TextAlign::CENTER_RIGHT, v);
    y += 22;
  }
  if (hosts().empty())
    it.print(160, 139, ui.small_, COL_MUTED, TextAlign::CENTER, "brak hostow");

  // --- pasek na samym dole: WiFi, font_tiny — ikona | SSID | moc sygnalu
  // (srodek) | IP (prawo). Ikona (24px) zostaje w pelnym rozmiarze — nie ma
  // mniejszego wariantu ikon — ale tekst odsuniety dalej, zeby nie nachodzil.
  it.filled_rectangle(L - 4, 196, R - L + 4, 1, COL_FRAME);
  it.print(L + 2, 210, ui.icons, COL_WIFI, TextAlign::CENTER_LEFT, ICON_WIFI);
  it.print(L + 32, 210, ui.tiny, COL_TEXT, TextAlign::CENTER_LEFT,
           esphome::wifi::global_wifi_component->wifi_ssid().c_str());
  if (std::isnan(rssi_dbm)) snprintf(v, sizeof v, "--");
  else snprintf(v, sizeof v, "%.0f dBm", rssi_dbm);
  it.print(160, 210, ui.tiny, wifi_color(rssi_dbm), TextAlign::CENTER, v);
  it.print(R - 4, 210, ui.tiny, COL_MUTED, TextAlign::CENTER_RIGHT, ip);
}

// ---------------------------------------------------------------- harmonogram stron

// kolejnosc: [glowny] + [polaczone szczegoly+dyski kazdego hosta] + [status]
inline int page_count() { return 1 + (int) hosts().size() + 1; }

inline void draw_page(Display &it, const Ui &ui, int page, bool rotation_locked, float rssi_dbm,
                      const char *ip, float esp_temp_c, float esp_uptime_s, bool mqtt_connected) {
  it.fill(COL_BG);
  if (!esphome::wifi::global_wifi_component->is_connected()) {
    draw_boot(it, ui);
    return;
  }
  const auto &v = hosts();
  int n = (int) v.size();
  int total = page_count();
  if (page >= total) page = 0;

  if (page == 0) {
    draw_main(it, ui);
  } else if (page <= n) {
    draw_host_combined(it, ui, v[page - 1]);
  } else {
    draw_status(it, ui, rssi_dbm, ip, esp_temp_c, esp_uptime_s, mqtt_connected);
  }
  draw_page_dots(it, page, total, rotation_locked);
}

}
