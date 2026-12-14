#pragma once
// Firmware update over the normal serial console - no BOOT button, no bootloader mode.
//
// Host protocol (implemented by tools/hlb.py):
//   host -> "!ota <size> <md5hex> [baud]\n"
//   dev  -> "OTA READY <chunk>"           (then switches baud if requested)
//   host -> <chunk bytes>                 dev -> "OTA ACK <total>"   ... repeat ...
//   dev  -> "OTA OK" and reboots          (or "OTA ERR <reason>")
#include <Arduino.h>

namespace SerialOta {
void run(const String& args);
}
