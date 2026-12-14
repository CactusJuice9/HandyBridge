#include "settings.h"
#include "config.h"
#include <Preferences.h>

Config cfg;
static Preferences prefs;

enum SType { S_INT, S_BOOL, S_STR };

struct Setting {
  const char* key;    // also the NVS key (max 15 chars)
  SType type;
  void* ptr;
  int defI;
  const char* defS;
  int minV, maxV;
  bool reboot;        // needs a reboot to take effect
  const char* help;
};

static const Setting TABLE[] = {
  {"lvName",     S_STR,  &cfg.lvName,     0, DEF_LV_NAME, 0, 0, true,  "Bluetooth name shown in the Lovense app (any name works)"},
  {"lvType",     S_STR,  &cfg.lvType,     0, DEF_LV_TYPE, 0, 0, false, "Lovense type code: BA = Solace Pro, H = Solace"},
  {"lvFw",       S_STR,  &cfg.lvFw,       0, DEF_LV_FW,   0, 0, false, "Firmware number reported in the DeviceType reply"},
  {"lvSvc",      S_STR,  &cfg.lvSvc,      0, DEF_LV_SVC,  0, 0, true,  "Lovense GATT service UUID (xxxx0001-...)"},
  {"lvId",       S_STR,  &cfg.lvId,       0, DEF_LV_ID,   0, 0, true,  "Toy ID (12 hex) reported to the app in DeviceType. \"-\" = chip MAC"},
  {"lvMac",      S_STR,  &cfg.lvMac,      0, "",          0, 0, true,  "Optional base MAC, 12 hex digits. Empty = chip default"},
  {"handyAddr",  S_STR,  &cfg.handyAddr,  0, "",          0, 0, false, "Only connect to this Handy address (aa:bb:..). Empty = first found"},
  {"strokeMin",  S_INT,  &cfg.strokeMin,  DEF_STROKE_MIN, nullptr, 0, 100, false, "Bottom of usable travel, %"},
  {"strokeMax",  S_INT,  &cfg.strokeMax,  DEF_STROKE_MAX, nullptr, 0, 100, false, "Top of usable travel, %"},
  {"invert",     S_BOOL, &cfg.invert,     DEF_INVERT,     nullptr, 0, 1,   false, "1 = flip direction"},
  {"durScale",   S_INT,  &cfg.durScale,   DEF_DUR_SCALE,  nullptr, 25, 400, false, "% multiplier on move duration (higher = smoother, more lag)"},
  {"minGap",     S_INT,  &cfg.minGap,     DEF_MIN_GAP_MS, nullptr, 20, 500, false, "Min ms between position commands to the Handy"},
  {"maxDur",     S_INT,  &cfg.maxDur,     DEF_MAX_DUR_MS, nullptr, 50, 5000, false, "Longest single move, ms"},
  {"velMin",     S_INT,  &cfg.velMin,     DEF_VEL_MIN,    nullptr, 0, 100, false, "Speed mode: Handy speed % at Lovense level 1"},
  {"velMax",     S_INT,  &cfg.velMax,     DEF_VEL_MAX,    nullptr, 0, 100, false, "Speed mode: Handy speed % at Lovense level 20"},
  {"velScale",   S_INT,  &cfg.velScale,   DEF_VEL_SCALE,  nullptr, 1, 100, false, "HAMP velocity units: 100 = 0..100, 1 = 0..1"},
  {"hampAnchor", S_INT,  &cfg.hampAnchor, DEF_HAMP_ANCHOR,nullptr, 0, 2,   false, "Solace stroke length anchor: 0 top, 1 center, 2 bottom"},
  {"posMode",    S_INT,  &cfg.posMode,    0,              nullptr, 0, 1,   false, "Position mode: 0 smoothed (ESP32 buffer + HDSP), 1 direct HDSP, 2 HSP (experimental)"},
  {"smoothDelay",S_INT,  &cfg.smoothDelay,250,            nullptr, 0, 2000, false, "Smoothed mode: how far behind live we play, ms (higher = smoother)"},
  {"smoothLead", S_INT,  &cfg.smoothLead, 3,              nullptr, 1, 6,   false, "Smoothed mode: aim this many steps ahead (overlapping moves = no mid-glide slowdowns)"},
  {"hspDelay",   S_INT,  &cfg.hspDelay,   200,            nullptr, 50, 2000, false, "Smooth mode buffer delay, ms (higher = smoother, more lag)"},
  {"stopMode",   S_INT,  &cfg.stopMode,   1,              nullptr, 0, 2,   false, "Position stop_on_target: 0 never, 1 always, 2 auto (flow while moving, park when held)"},
  {"idleStop",   S_INT,  &cfg.idleStop,   DEF_IDLE_STOP_MS,nullptr,0, 600000, false, "Stop speed mode after this many ms of app silence (0 = off)"},
  {"debug",      S_INT,  &cfg.debug,      DEF_DEBUG,      nullptr, 0, 2,   false, "Log level 0..2"},
  {"led",        S_INT,  &cfg.led,        DEF_LED_PIN,    nullptr, -1, 48, true, "Status LED GPIO, -1 = none"},
};
static const size_t N = sizeof(TABLE) / sizeof(TABLE[0]);

static void loadOne(const Setting& s) {
  switch (s.type) {
    case S_INT:  *(int*)s.ptr = prefs.getInt(s.key, s.defI); break;
    case S_BOOL: *(bool*)s.ptr = prefs.getBool(s.key, s.defI != 0); break;
    case S_STR:  *(String*)s.ptr = prefs.getString(s.key, s.defS); break;
  }
}

static String valueOf(const Setting& s) {
  switch (s.type) {
    case S_INT:  return String(*(int*)s.ptr);
    case S_BOOL: return String(*(bool*)s.ptr ? 1 : 0);
    case S_STR:  return *(String*)s.ptr;
  }
  return "";
}

namespace Settings {

void begin() {
  prefs.begin("hlbridge", false);
  for (size_t i = 0; i < N; i++) loadOne(TABLE[i]);
}

bool set(const String& key, const String& value, String& msg) {
  for (size_t i = 0; i < N; i++) {
    const Setting& s = TABLE[i];
    if (!key.equalsIgnoreCase(s.key)) continue;
    if (s.type == S_STR) {
      String v = value;
      if (v == "\"\"" || v == "-") v = "";   // allow clearing a string
      *(String*)s.ptr = v;
      prefs.putString(s.key, v);
    } else {
      long v = value.toInt();
      if (v < s.minV || v > s.maxV) {
        msg = String("ERR ") + s.key + " must be " + s.minV + ".." + s.maxV;
        return true;
      }
      if (s.type == S_INT) { *(int*)s.ptr = (int)v; prefs.putInt(s.key, (int)v); }
      else { *(bool*)s.ptr = v != 0; prefs.putBool(s.key, v != 0); }
    }
    msg = String("OK ") + s.key + " = " + valueOf(s) + (s.reboot ? "  (takes effect after !reboot)" : "");
    return true;
  }
  msg = "ERR unknown setting '" + key + "' (see !get)";
  return false;
}

void printAll() {
  Serial.println("---- settings (!set <key> <value>) ----");
  for (size_t i = 0; i < N; i++) {
    const Setting& s = TABLE[i];
    Serial.printf("  %-11s = %-38s %s%s\n", s.key, valueOf(s).c_str(), s.help, s.reboot ? " [reboot]" : "");
  }
}

void resetDefaults() {
  prefs.clear();
  for (size_t i = 0; i < N; i++) loadOne(TABLE[i]);
}

}  // namespace Settings
