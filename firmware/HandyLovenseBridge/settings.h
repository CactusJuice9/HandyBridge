#pragma once
#include <Arduino.h>

struct Config {
  // Lovense side
  String lvName, lvType, lvFw, lvSvc, lvMac, lvId;
  // Handy side
  String handyAddr;
  // Motion
  int strokeMin, strokeMax;
  bool invert;
  int durScale, minGap, maxDur;
  int velMin, velMax, velScale, hampAnchor;
  int idleStop;
  int stopMode;
  int posMode;
  int hspDelay;
  int smoothDelay;
  int smoothLead;
  // System
  int debug;
  int led;
};

extern Config cfg;

namespace Settings {
void begin();
// Returns true if the key exists. msg receives a human readable result.
bool set(const String& key, const String& value, String& msg);
void printAll();
void resetDefaults();
}
