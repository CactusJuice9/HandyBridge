#pragma once
// Lovense toy emulation: a BLE peripheral the Lovense Remote app connects to.
#include <Arduino.h>

namespace Lovense {
void begin();           // call after NimBLEDevice::init()
void loop();
bool connected();
String mac();           // MAC as reported in DeviceType (12 hex digits)
// Feed commands as if the app had sent them (serial testing). Replies are printed.
void inject(const String& cmds);
uint32_t lastCommandMs();
void printLog();            // recent app traffic (!lvlog)
}
