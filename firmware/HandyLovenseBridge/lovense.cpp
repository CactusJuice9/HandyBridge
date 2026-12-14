#include "lovense.h"
#include "config.h"
#include "settings.h"
#include "motion.h"
#include "handy.h"
#include <NimBLEDevice.h>
#include <deque>

namespace Lovense {

static NimBLEServer* server = nullptr;
static NimBLECharacteristic* txChr = nullptr;
static volatile bool isConnected = false;
static volatile bool connectEvt = false, disconnectEvt = false;
static volatile int discReason = 0;
static String macStr;
static uint32_t lastCmdAt = 0;

struct RxMsg { uint16_t n; char s[244]; };
static QueueHandle_t rxQ = nullptr;
static std::deque<String> txQ;           // only touched from loop()
static uint32_t lastTx = 0;

// stream statistics, printed once a second at debug level 1
static uint32_t posCount = 0, statT0 = 0;

static bool isStream(const String& c) {
  return c.startsWith("FSetSite:") || c.startsWith("Mply:") || c.startsWith("Thrusting:") ||
         c.startsWith("Vibrate") || c.startsWith("SetStroke:") || c == "Battery";
}

// ring buffer of recent app traffic, so a handshake can be inspected after the fact (!lvlog)
static const int LOGN = 200;
static String trafficLog[LOGN];
static int logHead = 0, logCount = 0;
static void logTraffic(const char* dir, const String& s) {
  trafficLog[logHead] = String(millis()) + " " + dir + " " + s;
  logHead = (logHead + 1) % LOGN;
  if (logCount < LOGN) logCount++;
}
void printLog() {
  Serial.println("---- recent Lovense app traffic (ms since boot) ----");
  for (int i = 0; i < logCount; i++) Serial.println("  " + trafficLog[(logHead - logCount + i + LOGN) % LOGN]);
  if (!logCount) Serial.println("  (none)");
}

bool connected() { return isConnected; }
String mac() { return macStr; }
uint32_t lastCommandMs() { return lastCmdAt; }

// ------------------------------------------------------------------ BLE callbacks (host task)
class RxCB : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo&) override {
    if (!rxQ) return;
    std::string v = c->getValue();
    RxMsg m;
    m.n = v.size() < sizeof(m.s) - 1 ? v.size() : sizeof(m.s) - 1;
    memcpy(m.s, v.data(), m.n);
    m.s[m.n] = 0;
    xQueueSend(rxQ, &m, 0);
  }
};
static RxCB rxCB;

class ServerCB : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer*, NimBLEConnInfo&) override { isConnected = true; connectEvt = true; }
  void onDisconnect(NimBLEServer*, NimBLEConnInfo&, int reason) override {
    isConnected = false; discReason = reason; disconnectEvt = true;
  }
};
static ServerCB serverCB;

// ------------------------------------------------------------------ helpers
static String deriveUuid(const String& svc, const char* idx) {
  // xxxx0001-.... -> xxxx0002-.... / xxxx0003-....
  String u = svc;
  if (u.length() >= 8) { u.setCharAt(4, idx[0]); u.setCharAt(5, idx[1]); u.setCharAt(6, idx[2]); u.setCharAt(7, idx[3]); }
  return u;
}

static void reply(const String& s, bool injected) {
  if (injected) { Serial.printf("[LV-SIM] reply: %s\n", s.c_str()); return; }
  if (!s.startsWith("OK")) logTraffic("<-", s);   // replies other than plain OK
  txQ.push_back(s);
  if (cfg.debug >= 2) Serial.printf("[LV->APP] %s\n", s.c_str());
}

static int argInt(const String& cmd, int idx) {     // idx-th ':'-separated argument
  int start = 0;
  for (int i = 0; i <= idx; i++) {
    start = cmd.indexOf(':', start);
    if (start < 0) return -1;
    start++;
  }
  int end = cmd.indexOf(':', start);
  return cmd.substring(start, end < 0 ? cmd.length() : end).toInt();
}


// ------------------------------------------------------------------ command handling
static void handleOne(String raw, bool injected) {
  raw.trim();
  if (!raw.length()) return;
  // Some app versions append ",<seq>" to a command; echo it back in the reply.
  String cmd = raw, seq = "";
  int comma = raw.indexOf(',');
  if (comma >= 0) { cmd = raw.substring(0, comma); seq = raw.substring(comma); }
  lastCmdAt = millis();

  if (!injected) logTraffic("->", raw);           // every command from the app
  if (cfg.debug >= 2 || (cfg.debug >= 1 && !isStream(cmd)) || injected)
    Serial.printf("[APP->LV] %s\n", raw.c_str());

  if (cmd == "DeviceType") {
    reply(cfg.lvType + ":" + cfg.lvFw + ":" + macStr + ";", injected);
  } else if (cmd == "Battery") {
    int b = Handy::battery();
    reply(String(b >= 0 ? b : 100) + seq + ";", injected);
  } else if (cmd == "Status") {
    reply("2" + seq + ";", injected);
  } else if (cmd == "PowerOff") {
    reply("OK" + seq + ";", injected);
    Motion::stopAll("app PowerOff");
  } else if (cmd.startsWith("FSetSite:")) {          // Solace Pro: absolute position 0..100
    int p = argInt(cmd, 0);
    reply("OK" + seq + ";", injected);
    if (p >= 0) { Motion::onPosition(p); posCount++; }
  } else if (cmd.startsWith("Mply:")) {               // Solace: speed (0..20) : stroke length (0..20)
    int s = argInt(cmd, 0), l = argInt(cmd, 1);
    reply("OK" + seq + ";", injected);
    if (s >= 0) Motion::onSpeed(s, l);
  } else if (cmd.startsWith("Thrusting:") || cmd.startsWith("Vibrate:") || cmd.startsWith("Vibrate1:")) {
    int s = argInt(cmd, 0);
    reply("OK" + seq + ";", injected);
    if (s >= 0) Motion::onSpeed(s, -1);
  } else if (cmd.startsWith("SetStroke:")) {           // stroke window min:max (0..100)
    int a = argInt(cmd, 0), b = argInt(cmd, 1);
    reply("OK" + seq + ";", injected);
    if (a >= 0 && b >= 0) Motion::onStroke(a, b);
  } else if (cmd == "GetStroke") {
    reply("Stroke:" + String(Motion::strokeLo()) + ":" + String(Motion::strokeHi()) + seq + ";", injected);
  } else if (cmd == "GetLight") {
    reply("Light:1" + seq + ";", injected);
  } else if (cmd == "GetAS") {
    reply("AutoSwith:0:0" + seq + ";", injected);
  } else {
    // Real toys answer unsupported commands with "unkown,<command>;" (sic - Lovense's spelling).
    // Answering "OK" to e.g. GetCap (a binary capability query) confuses the app.
    reply("unkown," + raw + ";", injected);
    Serial.printf("[LV] unsupported command '%s' (answered unkown)\n", raw.c_str());
  }
}

static void handleWrite(const char* s, bool injected) {
  String all = s;
  int start = 0;
  while (start < (int)all.length()) {
    int semi = all.indexOf(';', start);
    if (semi < 0) { handleOne(all.substring(start), injected); break; }
    handleOne(all.substring(start, semi), injected);
    start = semi + 1;
  }
}

void inject(const String& cmds) { handleWrite(cmds.c_str(), true); }

// ------------------------------------------------------------------ setup / loop
void begin() {
  rxQ = xQueueCreate(24, sizeof(RxMsg));

  std::string a = NimBLEDevice::getAddress().toString();   // "aa:bb:cc:dd:ee:ff"
  macStr = "";
  for (char ch : a) if (ch != ':') macStr += (char)toupper(ch);
  if (cfg.lvId.length() == 12) { macStr = cfg.lvId; macStr.toUpperCase(); }

  server = NimBLEDevice::createServer();
  server->setCallbacks(&serverCB);
  server->advertiseOnDisconnect(true);

  String svcU = cfg.lvSvc;
  NimBLEService* svc = server->createService(svcU.c_str());
  NimBLECharacteristic* rx = svc->createCharacteristic(deriveUuid(svcU, "0002").c_str(),
                                                       NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  rx->setCallbacks(&rxCB);
  txChr = svc->createCharacteristic(deriveUuid(svcU, "0003").c_str(), NIMBLE_PROPERTY::NOTIFY);
  server->start();

  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  NimBLEAdvertisementData ad, sr;
  ad.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  ad.addServiceUUID(NimBLEUUID(svcU.c_str()));
  sr.setName(cfg.lvName.c_str());
  adv->setAdvertisementData(ad);
  adv->setScanResponseData(sr);
  adv->enableScanResponse(true);
  adv->start();
  Serial.printf("[LV] advertising as '%s' type %s, mac %s\n", cfg.lvName.c_str(), cfg.lvType.c_str(), macStr.c_str());
  statT0 = millis();
}

void loop() {
  if (connectEvt) { connectEvt = false; logTraffic("**", "app connected"); Serial.println("[LV] Lovense app CONNECTED"); }
  if (disconnectEvt) {
    disconnectEvt = false;
    txQ.clear();
    logTraffic("**", "app disconnected, reason " + String(discReason));
    Serial.printf("[LV] Lovense app disconnected (reason %d)\n", discReason);
    Motion::stopAll("app disconnected");
    NimBLEDevice::startAdvertising();
  }

  RxMsg m;
  int budget = 8;
  while (budget-- && rxQ && xQueueReceive(rxQ, &m, 0) == pdTRUE) handleWrite(m.s, false);

  // Notifications are paced so a burst of replies never overruns the phone.
  if (!txQ.empty() && millis() - lastTx >= 8) {
    if (isConnected && txChr) {
      const String& s = txQ.front();
      txChr->notify((const uint8_t*)s.c_str(), s.length());
    }
    txQ.pop_front();
    lastTx = millis();
  }

  if (cfg.debug >= 1 && millis() - statT0 >= 1000) {
    if (posCount) Serial.printf("[LV] position stream: %u pts/s\n", posCount);
    posCount = 0;
    statT0 = millis();
  }
}

}  // namespace Lovense
