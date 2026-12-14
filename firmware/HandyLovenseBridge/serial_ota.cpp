#include "serial_ota.h"
#include "motion.h"
#include <Update.h>

namespace SerialOta {

static const size_t CHUNK = 4096;   // bigger chunks = fewer USB round trips

static void restoreBaud(uint32_t baud) {
#if !ARDUINO_USB_CDC_ON_BOOT
  if (baud) { Serial.flush(); delay(50); Serial.updateBaudRate(115200); }
#else
  (void)baud;
#endif
}

void run(const String& args) {
  int s1 = args.indexOf(' ');
  size_t size = args.substring(0, s1 < 0 ? args.length() : s1).toInt();
  String rest = s1 < 0 ? "" : args.substring(s1 + 1);
  rest.trim();
  int s2 = rest.indexOf(' ');
  String md5 = s2 < 0 ? rest : rest.substring(0, s2);
  uint32_t baud = s2 < 0 ? 0 : rest.substring(s2 + 1).toInt();

  if (size == 0) { Serial.println("OTA ERR usage: !ota <size> <md5> [baud]"); return; }
  Motion::stopAll("firmware update");

  if (!Update.begin(size)) {
    Serial.printf("OTA ERR begin: %s (no OTA partition? flash once with: hlb.py flash --esptool)\n", Update.errorString());
    return;
  }
  if (md5.length() == 32) Update.setMD5(md5.c_str());

  Serial.printf("OTA READY %u\n", (unsigned)CHUNK);
#if !ARDUINO_USB_CDC_ON_BOOT
  if (baud) { Serial.flush(); delay(50); Serial.updateBaudRate(baud); }
#endif

  static uint8_t buf[CHUNK];
  size_t got = 0;
  while (got < size) {
    size_t want = size - got < CHUNK ? size - got : CHUNK;
    size_t n = 0;
    uint32_t t0 = millis();
    while (n < want) {
      int avail = Serial.available();
      if (avail > 0) {
        n += Serial.readBytes(buf + n, min((size_t)avail, want - n));
        t0 = millis();
      } else if (millis() - t0 > 8000) {
        Update.abort();
        restoreBaud(baud);
        Serial.printf("OTA ERR timeout at %u\n", (unsigned)got);
        return;
      } else {
        delay(1);
      }
    }
    if (Update.write(buf, n) != n) {
      Update.abort();
      restoreBaud(baud);
      Serial.printf("OTA ERR write: %s\n", Update.errorString());
      return;
    }
    got += n;
    Serial.printf("OTA ACK %u\n", (unsigned)got);
  }
  if (!Update.end(true)) {
    restoreBaud(baud);
    Serial.printf("OTA ERR verify: %s\n", Update.errorString());
    return;
  }
  Serial.println("OTA OK rebooting");
  Serial.flush();
  delay(300);
  ESP.restart();
}

}  // namespace SerialOta
