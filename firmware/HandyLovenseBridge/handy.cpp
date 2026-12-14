#include "handy.h"
#include "config.h"
#include "settings.h"
#include <NimBLEDevice.h>

namespace Handy {

// ------------------------------------------------------------------ state
static State st = ST_IDLE;
static NimBLEClient* client = nullptr;
static NimBLERemoteCharacteristic* cmdChr = nullptr;
static bool cmdWithResponse = true;
static bool fw3 = false;
static bool hasBattery = false;
static bool quietErrors = false;
static uint32_t lastFw3Write = 0;

static volatile bool foundFlag = false;
static NimBLEAddress foundAddr;
static char foundName[40] = {0};
static volatile bool disconnectedFlag = false;
static volatile int disconnectReason = 0;

static int curMode = MODE_UNKNOWN;
static int batteryLevel = -1;
static float lastHampVel = 0;
static bool hampPlaying = false;
static String connName, connAddr;

static uint32_t nextId = 1;
static uint32_t waitId = 0;
static bool waitDone = false;
static Result waitRes;

static uint32_t nextScanAt = 0;
static uint32_t lastKeepalive = 0;
static uint8_t failCount = 0;

// notifications are copied here by the BLE host task and decoded in loop()
struct Notif { uint16_t n; uint8_t d[250]; };
static QueueHandle_t notifQ = nullptr;

// recently seen advertisers (diagnostics for "can't find my Handy")
struct Seen { char addr[18]; char name[24]; int rssi; };
static Seen seen[12];
static uint8_t seenCount = 0;
static portMUX_TYPE seenMux = portMUX_INITIALIZER_UNLOCKED;

// ------------------------------------------------------------------ names
const char* modeName(int m) {
  switch (m) {
    case MODE_HAMP: return "HAMP"; case MODE_HSSP: return "HSSP"; case MODE_HDSP: return "HDSP";
    case MODE_MAINTENANCE: return "MAINT"; case MODE_HSP: return "HSP"; case MODE_OTA: return "OTA";
    case MODE_BUTTON: return "BUTTON"; case MODE_IDLE: return "IDLE"; case MODE_HVP: return "HVP";
    case MODE_HRPP: return "HRPP"; case MODE_DISABLED: return "DISABLED";
  }
  return "?";
}
const char* stateName() {
  switch (st) {
    case ST_IDLE: return "idle"; case ST_SCANNING: return "scanning";
    case ST_CONNECTING: return "connecting"; case ST_READY: return "ready";
  }
  return "?";
}
State state() { return st; }
bool ready() { return st == ST_READY && client && client->isConnected(); }
int mode() { return curMode; }
int battery() { return batteryLevel; }
String address() { return connAddr; }
String name() { return connName; }
float hampVelocity() { return lastHampVel; }
bool hampRunning() { return hampPlaying; }
bool isFw3() { return fw3; }

// ------------------------------------------------------------------ BLE callbacks (host task!)
class ScanCB : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* d) override {
    std::string nm = d->getName();
    std::string ad = d->getAddress().toString();
    portENTER_CRITICAL(&seenMux);
    {
      int slot = -1;
      for (int i = 0; i < seenCount; i++) if (strcmp(seen[i].addr, ad.c_str()) == 0) { slot = i; break; }
      if (slot < 0) { slot = seenCount < 12 ? seenCount++ : 11; }
      strlcpy(seen[slot].addr, ad.c_str(), sizeof(seen[slot].addr));
      if (!nm.empty()) strlcpy(seen[slot].name, nm.c_str(), sizeof(seen[slot].name));
      seen[slot].rssi = d->getRSSI();
    }
    portEXIT_CRITICAL(&seenMux);

    if (foundFlag) return;
    String n = nm.c_str();
    String nl = n; nl.toLowerCase();
    bool byName = nl.startsWith("ohd_") || nl.indexOf("handy") >= 0;
    bool bySvc = d->isAdvertisingService(NimBLEUUID(HANDY_SVC_UUID));
    if (!(byName || bySvc)) return;
    if (cfg.handyAddr.length() && !cfg.handyAddr.equalsIgnoreCase(ad.c_str())) return;
    foundAddr = d->getAddress();
    strlcpy(foundName, nm.c_str(), sizeof(foundName));
    foundFlag = true;
    NimBLEDevice::getScan()->stop();
  }
  void onScanEnd(const NimBLEScanResults&, int) override {}
};
static ScanCB scanCB;

class ClientCB : public NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient*, int reason) override {
    disconnectReason = reason;
    disconnectedFlag = true;
  }
};
static ClientCB clientCB;

static void onNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  if (!notifQ) return;
  Notif m;
  m.n = len > sizeof(m.d) ? sizeof(m.d) : len;
  memcpy(m.d, data, m.n);
  xQueueSend(notifQ, &m, 0);
}

// ------------------------------------------------------------------ protobuf decode
static void hexdump(const char* tag, const uint8_t* d, size_t n) {
  Serial.printf("%s", tag);
  for (size_t i = 0; i < n; i++) Serial.printf("%02X ", d[i]);
  Serial.println();
}

// Decodes a "state-ish" message into r.f[1..5]. If field 1 is itself a message
// (e.g. ResponseHampStart{HampState state=1}) it descends one level.
static void decodeInner(const uint8_t* p, size_t n, Result& r, int depth = 0) {
  PbReader rd(p, n);
  PbField f;
  while (rd.next(f)) {
    if (f.wt == 2 && f.num == 1 && depth == 0) { decodeInner(f.p, f.n, r, 1); continue; }
    if (f.num < 6) {
      if (f.wt == 5) r.f[f.num] = f.asFloat();
      else if (f.wt == 0) r.f[f.num] = (float)(int64_t)f.v;
    }
  }
}

static void decodeError(const uint8_t* p, size_t n, Result& r) {
  PbReader rd(p, n);
  PbField f;
  r.isError = true;
  while (rd.next(f)) {
    if (f.num == 1 && f.wt == 0) r.errCode = (int32_t)f.v;
    else if (f.num == 2 && f.wt == 2) {
      size_t k = f.n < sizeof(r.errMsg) - 1 ? f.n : sizeof(r.errMsg) - 1;
      memcpy(r.errMsg, f.p, k); r.errMsg[k] = 0;
    }
  }
}

static void applyState(uint32_t field, const Result& r, bool isNotif) {
  if (field == REQ_BATTERY_GET || (isNotif && field == 705)) batteryLevel = (int)r.f[1];
  if (field == REQ_MODE_GET || field == REQ_MODE_SET || (isNotif && field == 700)) {
    int nm = (int)r.f[1];
    if (nm != curMode && cfg.debug >= 1) Serial.printf("[HANDY] mode -> %s\n", modeName(nm));
    curMode = nm;
  }
  if ((field >= 720 && field <= 725)) {   // HampState (response or notification 720)
    hampPlaying = r.f[1] > 0.5f;
    lastHampVel = r.f[2];
    if (cfg.debug >= 2)
      Serial.printf("[HANDY] hamp %s vel=%.3f zone=%.2f..%.2f\n", hampPlaying ? "RUN" : "STOP", r.f[2], r.f[4], r.f[5]);
  }
}

static uint32_t hspWarnAt = 0;
static void hspState(uint32_t field, const Result& r) {
  // HspState: play_state=1 points=2 max_points=3 current_point=4 current_time=5
  if (cfg.debug >= 2)
    Serial.printf("[HANDY] hsp state=%d points=%d/%d cur=%d time=%d\n", (int)r.f[1], (int)r.f[2], (int)r.f[3], (int)r.f[4], (int)r.f[5]);
  if (r.f[3] > 0 && r.f[2] >= r.f[3] - 2 && millis() - hspWarnAt > 5000) {
    hspWarnAt = millis();
    Serial.printf("[HANDY] WARNING: HSP buffer full (%d/%d points)\n", (int)r.f[2], (int)r.f[3]);
  }
}

static const char* notifName(uint32_t f) {
  switch (f) {
    case 700: return "mode changed"; case 701: return "stroke changed"; case 703: return "button";
    case 705: return "battery changed"; case 706: return "ERROR"; case 707: return "idle timeout";
    case 720: return "hamp changed"; case 740: return "hdsp changed";
    case 1000: return "TEMPERATURE HIGH"; case 1001: return "temperature ok";
    case 1002: return "SLIDER BLOCKED"; case 1003: return "slider unblocked";
    case 1004: return "LOW MEMORY"; case 2000: return "settings changed";
  }
  return "notification";
}

static void handleRpc(const uint8_t* d, size_t n) {
  if (cfg.debug >= 2) hexdump("[HANDY<-] ", d, n);
  PbReader rd(d, n);
  PbField f;
  uint32_t which = 0; const uint8_t* body = nullptr; size_t bn = 0;
  while (rd.next(f)) {
    if (f.wt == 2 && f.num >= 2 && f.num <= 5) { which = f.num; body = f.p; bn = f.n; }
  }
  if (which == 4) {                          // Response
    Result r; r.gotResponse = true;
    uint32_t id = 0;
    PbReader rr(body, bn);
    while (rr.next(f)) {
      if (f.num == 1 && f.wt == 0) id = (uint32_t)f.v;
      else if (f.num == 2 && f.wt == 2) decodeError(f.p, f.n, r);
      else if (f.wt == 2) { r.field = f.num; decodeInner(f.p, f.n, r); }
    }
    if (!r.isError && r.field >= 860 && r.field <= 870) hspState(r.field, r);
    if (r.isError && !(quietErrors && id == waitId)) Serial.printf("[HANDY] request #%u rejected: code %d %s\n", id, r.errCode, r.errMsg);
    else applyState(r.field, r, false);
    if (waitId && id == waitId) { waitRes = r; waitDone = true; }
  } else if (which == 5) {                   // Notification
    PbReader rr(body, bn);
    while (rr.next(f)) {
      if (f.wt != 2) continue;
      Result r;
      if (f.num == 706) {
        decodeError(f.p, f.n, r);
        Serial.printf("[HANDY] device error %d: %s\n", r.errCode, r.errMsg);
      } else {
        decodeInner(f.p, f.n, r);
        applyState(f.num, r, true);
      }
      bool loud = f.num == 1000 || f.num == 1002 || f.num == 1004 || f.num == 707;
      if (loud || cfg.debug >= 2) Serial.printf("[HANDY] event: %s (%u)\n", notifName(f.num), f.num);
    }
  }
}

static void pump() {
  Notif m;
  while (notifQ && xQueueReceive(notifQ, &m, 0) == pdTRUE) handleRpc(m.d, m.n);
}

// ------------------------------------------------------------------ requests
uint32_t send(uint32_t field, const PbWriter* params) {
  if (!ready() || !cmdChr || fw3) return 0;
  uint32_t id = nextId++;
  if (nextId == 0) nextId = 1;
  PbWriter req;  req.sub(field, params); req.u32(2, id);         // Request { params, id = 2 }
  PbWriter rpc;  rpc.u32(1, 1); rpc.sub(2, &req);                 // RpcMessage { type = REQUEST, request = 2 }
  if (cfg.debug >= 2) hexdump("[HANDY->] ", rpc.buf, rpc.len);
  bool ok = cmdChr->writeValue(rpc.buf, rpc.len, cmdWithResponse);
  if (!ok) {
    if (cfg.debug >= 1) Serial.printf("[HANDY] write failed (req %u)\n", field);
    return 0;
  }
  return id;
}

bool call(uint32_t field, const PbWriter* params, uint32_t timeoutMs, Result* out) {
  waitDone = false;
  quietErrors = (field == REQ_BATTERY_GET);
  waitId = send(field, params);
  if (!waitId) return false;
  uint32_t t0 = millis();
  while (!waitDone && millis() - t0 < timeoutMs) {
    pump();
    if (!waitDone) delay(2);
  }
  waitId = 0;
  if (out) *out = waitRes;
  return waitDone && !waitRes.isError;
}

// ---- FW3 "handyplug": Payload{ repeated Message messages = 1 }, Message{ oneof: Ping=102, LinearCmd=403 }
static bool fw3Write(const PbWriter& msg) {
  PbWriter payload; payload.sub(1, &msg);
  if (cfg.debug >= 2) hexdump("[HANDY3->] ", payload.buf, payload.len);
  lastFw3Write = millis();
  return cmdChr->writeValue(payload.buf, payload.len, cmdWithResponse);
}

bool linear(float pos, uint32_t durMs) {
  if (!ready() || !fw3 || !cmdChr) return false;
  PbWriter vec;  vec.u32(2, durMs); vec.f64(3, (double)pos);         // Vector{ index=1, duration=2, position=3 }
  PbWriter lin;  lin.u32(1, nextId++); lin.sub(3, &vec);              // LinearCmd{ id=1, device_index=2, vectors=3 }
  PbWriter msg;  msg.sub(403, &lin);
  return fw3Write(msg);
}

static void fw3Ping() {
  PbWriter ping; ping.u32(1, nextId++);
  PbWriter msg;  msg.sub(102, &ping);
  fw3Write(msg);
}

bool setMode(int m) {
  if (fw3) return m == MODE_HDSP;   // FW3 has a single position mode
  PbWriter p; p.u32(1, (uint32_t)m);   // MODE_HAMP (0) is encoded as an empty message - proto3 default
  Result r;
  bool ok = call(REQ_MODE_SET, &p, 1000, &r);
  if (ok) curMode = m;
  else Serial.printf("[HANDY] could not switch to %s mode%s\n", modeName(m), r.gotResponse ? "" : " (no response)");
  return ok;
}

// ------------------------------------------------------------------ connection
static void startScan() {
  NimBLEScan* s = NimBLEDevice::getScan();
  if (s->isScanning()) return;
  foundFlag = false;
  s->setScanCallbacks(&scanCB, false);
  s->setActiveScan(true);
  s->setInterval(160);
  s->setWindow(80);          // 50% duty: leaves radio time for the phone link
  s->start(0, false, true);  // scan until we find it
  st = ST_SCANNING;
  if (cfg.debug >= 1) Serial.println("[HANDY] scanning... (turn the Handy on; Bluetooth mode)");
}

static void dumpServices() {
  Serial.println("[HANDY] services on this device:");
  const std::vector<NimBLERemoteService*>& svcs = client->getServices(true);
  for (auto* s : svcs) {
    Serial.printf("   service %s\n", s->getUUID().toString().c_str());
    const std::vector<NimBLERemoteCharacteristic*>& chrs = s->getCharacteristics(true);
    for (auto* c : chrs)
      Serial.printf("      char %s  %s%s%s%s\n", c->getUUID().toString().c_str(),
                    c->canWrite() ? "W " : "", c->canWriteNoResponse() ? "WnR " : "",
                    c->canNotify() ? "N " : "", c->canIndicate() ? "I " : "");
  }
}

static bool doConnect() {
  st = ST_CONNECTING;
  Serial.printf("[HANDY] found '%s' %s - connecting\n", foundName, foundAddr.toString().c_str());
  if (!client) {
    client = NimBLEDevice::createClient();
    client->setClientCallbacks(&clientCB, false);
    client->setConnectTimeout(8000);              // milliseconds in NimBLE 2.x
    client->setConnectionParams(12, 24, 0, 400);  // 15-30 ms interval, 4 s supervision timeout
  }
  if (!client->connect(foundAddr, true, false, true)) {
    Serial.println("[HANDY] connect failed");
    return false;
  }
  NimBLERemoteService* svc = client->getService(HANDY_SVC_UUID);
  if (!svc) {
    NimBLERemoteService* s3 = client->getService(HANDY3_SVC_UUID);
    NimBLERemoteCharacteristic* c3 = s3 ? s3->getCharacteristic(HANDY3_CMD_UUID) : nullptr;
    if (!c3) {
      Serial.println("[HANDY] no known Handy service (FW4 or FW3) on this device");
      dumpServices();
      client->disconnect();
      return false;
    }
    fw3 = true;
    cmdChr = c3;
    cmdWithResponse = c3->canWrite();
    connName = foundName;
    connAddr = foundAddr.toString().c_str();
    curMode = MODE_HDSP;
    hampPlaying = false;
    batteryLevel = -1;
    st = ST_READY;
    lastKeepalive = millis();
    Serial.printf("[HANDY] READY (FW3 / legacy Bluetooth protocol - position only, speed mode is generated by the bridge) name=%s mtu=%u\n",
                  connName.c_str(), client->getMTU());
    return true;
  }
  fw3 = false;
  cmdChr = svc->getCharacteristic(HANDY_CMD_UUID);
  NimBLERemoteCharacteristic* evt = svc->getCharacteristic(HANDY_EVT_UUID);
  if (!cmdChr || !evt) {
    Serial.println("[HANDY] expected characteristics missing");
    dumpServices();
    client->disconnect();
    return false;
  }
  cmdWithResponse = cmdChr->canWrite() || !cmdChr->canWriteNoResponse();
  bool sub = evt->canNotify() ? evt->subscribe(true, onNotify, true)
                              : evt->subscribe(false, onNotify, true);
  if (!sub) Serial.println("[HANDY] warning: subscribe failed - responses will be missing");

  connName = foundName;
  connAddr = foundAddr.toString().c_str();
  curMode = MODE_UNKNOWN;
  hampPlaying = false;
  st = ST_READY;

  // Handshake: battery (also tests whether we need to pair), then current mode.
  Result r;
  // Any decoded reply - even an error such as "Not supported" on a battery-less Handy 1 -
  // proves the RPC link works. Only total silence means we may need an encrypted link.
  call(REQ_BATTERY_GET, nullptr, 1500, &r);
  hasBattery = r.gotResponse && !r.isError;
  if (!r.gotResponse) {
    Serial.println("[HANDY] no reply to first request - trying an encrypted link");
    client->secureConnection();
    call(REQ_BATTERY_GET, nullptr, 2000, &r);
    hasBattery = r.gotResponse && !r.isError;
    if (!r.gotResponse) Serial.println("[HANDY] still no reply. Commands may be ignored - check with !set debug 2");
  }
  call(REQ_MODE_GET, nullptr, 1000, &r);
  Serial.printf("[HANDY] READY  name=%s addr=%s mtu=%u battery=%d%% mode=%s\n", connName.c_str(),
                connAddr.c_str(), client->getMTU(), batteryLevel, modeName(curMode));
  lastKeepalive = millis();
  return true;
}

void begin() {
  notifQ = xQueueCreate(16, sizeof(Notif));
  nextScanAt = millis() + 300;
}

void loop() {
  pump();

  if (disconnectedFlag) {
    disconnectedFlag = false;
    if (st == ST_READY) Serial.printf("[HANDY] disconnected (reason %d)\n", disconnectReason);
    st = ST_IDLE;
    cmdChr = nullptr;
    curMode = MODE_UNKNOWN;
    hampPlaying = false;
    nextScanAt = millis() + 1000;
  }

  if (st == ST_IDLE && (int32_t)(millis() - nextScanAt) >= 0) startScan();

  if (st == ST_SCANNING && foundFlag) {
    if (!doConnect()) {
      st = ST_IDLE;
      failCount++;
      nextScanAt = millis() + (failCount > 3 ? 5000 : 1500);
    } else {
      failCount = 0;
    }
    foundFlag = false;
  }

  // Light keepalive so an idle link (and our battery value) stays fresh.
  if (ready() && fw3) {
    if (millis() - lastFw3Write > 3000) fw3Ping();
  } else if (ready() && millis() - lastKeepalive > 30000) {
    lastKeepalive = millis();
    send(hasBattery ? REQ_BATTERY_GET : REQ_MODE_GET);
  }
}

void disconnect() {
  if (client && client->isConnected()) client->disconnect();
}

void forgetAndRescan() {
  disconnect();
  NimBLEDevice::getScan()->stop();
  st = ST_IDLE;
  nextScanAt = millis() + 500;
}

void printSeen() {
  Serial.println("---- BLE devices seen while scanning ----");
  portENTER_CRITICAL(&seenMux);
  Seen copy[12]; uint8_t n = seenCount;
  memcpy(copy, seen, sizeof(copy));
  portEXIT_CRITICAL(&seenMux);
  for (int i = 0; i < n; i++) Serial.printf("  %s  %4d dBm  %s\n", copy[i].addr, copy[i].rssi, copy[i].name);
  if (!n) Serial.println("  (none yet)");
}

}  // namespace Handy
