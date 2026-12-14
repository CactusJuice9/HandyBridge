#pragma once
// Translates Lovense stroker commands into Handy FW4 motion requests.
//   Position stream (Solace Pro "FSetSite")  -> HDSP  "go to xp over t ms"
//   Speed + stroke  (Solace "Mply"/"Thrusting"/"SetStroke") -> HAMP oscillation
#include <Arduino.h>

namespace Motion {
void onPosition(int pos);            // 0..100
void onSpeed(int speed, int len);    // speed 0..20, len 0..20 or -1 = unchanged
void onStroke(int lo, int hi);       // 0..100 window from the app
void stopAll(const char* why);
void loop();
void demo(const String& kind);       // "pos", "speed", "stop"
int strokeLo();
int strokeHi();
String status();
}
