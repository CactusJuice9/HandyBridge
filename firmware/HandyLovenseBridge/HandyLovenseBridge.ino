// =====================================================================
//  Handy <-> Lovense Bridge  (ESP32)
//  Makes The Handy (firmware 4, Bluetooth) appear to the Lovense Remote
//  app as a Lovense Solace Pro / Solace, so it can be driven locally or
//  through Lovense long-distance control.
//
//  Phone (Lovense Remote) --BLE--> [ESP32 peripheral | ESP32 central] --BLE--> The Handy
//
//  Author: CactusJuice. License: MIT. See README.md for everything.
// =====================================================================
#include <NimBLEDevice.h>
#include <esp_mac.h>
#include "config.h"
#include "settings.h"
#include "handy.h"
#include "lovense.h"
#include "motion.h"
#include "serial_ota.h"
#include <esp_partition.h>
#include <esp_ota_ops.h>

static String lineBuf;
static uint32_t ledT = 0;
static bool ledOn = false;

static void printHelp() {
  Serial.println(F(
    "\n==== Handy-Lovense Bridge commands ====\n"
    "  !status              one-line state summary\n"
    "  !get                 list all settings\n"
    "  !set <key> <value>   change + save a setting (\"-\" clears text)\n"
    "  !defaults            factory-reset all settings\n"
    "  !lv <cmds>           inject Lovense commands as if from the app, e.g. !lv FSetSite:80;\n"
    "  !pos <0-100>         shortcut for !lv FSetSite:<n>;\n"
    "  !speed <0-20> [len]  shortcut for !lv Mply:<s>:<len>;\n"
    "  !stroke <lo> <hi>    shortcut for !lv SetStroke:<lo>:<hi>;\n"
    "  !demo pos|speed|stop built-in test motion (no phone needed)\n"
    "  !stop                stop all motion\n"
    "  !lvlog               recent Lovense app commands/replies (handshake debugging)\n"
    "  !seen                BLE devices seen while scanning for the Handy\n"
    "  !rescan              drop the Handy link and scan again\n"
    "  !handymode <n>       force Handy mode (0 HAMP, 2 HDSP, 7 IDLE)\n"
    "  !parts               show flash partitions / whether serial update works\n"
    "  !reboot              restart the ESP32\n"
    "  !ping                -> PONG (used by the flashing tool)\n"
    "  !ota <size> <md5>    serial firmware update (used by tools/hlb.py)\n"));
}

static void printStatus() {
  Serial.printf("STATUS v%s | handy=%s %s batt=%d%% mode=%s | app=%s | %s | heap=%u\n", BRIDGE_VERSION,
                Handy::stateName(), Handy::name().c_str(), Handy::battery(), Handy::modeName(Handy::mode()),
                Lovense::connected() ? "connected" : "advertising", Motion::status().c_str(),
                (unsigned)ESP.getFreeHeap());
}

static void printPartitions() {
  Serial.println("---- flash partitions ----");
  const esp_partition_t* run = esp_ota_get_running_partition();
  esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
  while (it) {
    const esp_partition_t* p = esp_partition_get(it);
    Serial.printf("  %-10s type %d sub 0x%02x  @0x%06x  %7u bytes%s\n", p->label, p->type, p->subtype,
                  (unsigned)p->address, (unsigned)p->size, p == run ? "  <- running" : "");
    it = esp_partition_next(it);
  }
  esp_partition_iterator_release(it);
  Serial.println(esp_ota_get_next_update_partition(nullptr) ? "  serial update: supported"
                                                             : "  serial update: NOT possible (no OTA slot) - reflash once with esptool");
}

static void handleLine(String line) {
  line.trim();
  if (!line.length()) return;
  String cmd = line, arg = "";
  int sp = line.indexOf(' ');
  if (sp > 0) { cmd = line.substring(0, sp); arg = line.substring(sp + 1); arg.trim(); }

  if (cmd == "!help" || cmd == "help" || cmd == "?") printHelp();
  else if (cmd == "!ping") Serial.printf("PONG HLB %s\n", BRIDGE_VERSION);
  else if (cmd == "!status") printStatus();
  else if (cmd == "!get") Settings::printAll();
  else if (cmd == "!set") {
    int s2 = arg.indexOf(' ');
    String k = s2 < 0 ? arg : arg.substring(0, s2);
    String v = s2 < 0 ? "" : arg.substring(s2 + 1);
    v.trim();
    String msg;
    Settings::set(k, v, msg);
    Serial.println(msg);
  }
  else if (cmd == "!defaults") { Settings::resetDefaults(); Serial.println("OK defaults restored (some need !reboot)"); }
  else if (cmd == "!lv") Lovense::inject(arg);
  else if (cmd == "!pos") Lovense::inject("FSetSite:" + arg + ";");
  else if (cmd == "!speed") {
    arg.replace(' ', ':');
    Lovense::inject("Mply:" + arg + (arg.indexOf(':') < 0 ? ":20;" : ";"));
  }
  else if (cmd == "!stroke") { arg.replace(' ', ':'); Lovense::inject("SetStroke:" + arg + ";"); }
  else if (cmd == "!demo") Motion::demo(arg);
  else if (cmd == "!stop") Motion::stopAll("console");
  else if (cmd == "!seen") Handy::printSeen();
  else if (cmd == "!rescan") Handy::forgetAndRescan();
  else if (cmd == "!handymode") Serial.println(Handy::setMode(arg.toInt()) ? "OK" : "ERR");
  else if (cmd == "!reboot") { Serial.println("rebooting"); Serial.flush(); delay(100); ESP.restart(); }
  else if (cmd == "!ota") SerialOta::run(arg);
  else if (cmd == "!parts") printPartitions();
  else if (cmd == "!lvlog") Lovense::printLog();
  else Serial.printf("unknown command '%s' - type !help\n", cmd.c_str());
}

static void consoleLoop() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (lineBuf.length()) { String l = lineBuf; lineBuf = ""; handleLine(l); }
      // !ota consumes the binary stream itself, so we must return right after a command
      return;
    }
    if (lineBuf.length() < 300) lineBuf += c;
  }
}

static void ledLoop() {
  if (cfg.led < 0) return;
  uint32_t period;
  if (Handy::ready() && Lovense::connected()) period = 0;       // solid: all linked
  else if (Handy::ready()) period = 250;                         // fast: waiting for app
  else period = 1000;                                            // slow: looking for Handy
  bool want = period == 0 ? true : ((millis() / period) & 1);
  if (want != ledOn) { ledOn = want; digitalWrite(cfg.led, want ? HIGH : LOW); }
}

static void applyMacOverride() {
  if (cfg.lvMac.length() != 12) return;
  uint8_t mac[6];
  for (int i = 0; i < 6; i++) mac[i] = (uint8_t)strtol(cfg.lvMac.substring(i * 2, i * 2 + 2).c_str(), nullptr, 16);
  mac[0] &= 0xFE;   // must be a unicast address
  esp_base_mac_addr_set(mac);
}

void setup() {
  Serial.setRxBufferSize(8192);
  Serial.begin(115200);
  delay(300);
  Settings::begin();
  Serial.printf("\n\n=== Handy-Lovense Bridge v%s ===  (type !help)\n", BRIDGE_VERSION);

  if (cfg.led >= 0) { pinMode(cfg.led, OUTPUT); digitalWrite(cfg.led, LOW); }
  applyMacOverride();

  NimBLEDevice::init(cfg.lvName.c_str());
  NimBLEDevice::setMTU(247);
  NimBLEDevice::setPower(9);
  NimBLEDevice::setSecurityAuth(true, false, true);          // bond if a peer asks; no PIN
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

  Lovense::begin();
  Handy::begin();
  printStatus();
}

void loop() {
  consoleLoop();
  Lovense::loop();
  Handy::loop();
  Motion::loop();
  ledLoop();

  static uint32_t lastStat = 0;
  if (cfg.debug >= 1 && millis() - lastStat > 15000) { lastStat = millis(); printStatus(); }
  delay(1);
}
