#include "motion.h"
#include "handy.h"
#include "lovense.h"
#include "settings.h"

namespace Motion {

enum Input { IN_NONE, IN_POS, IN_SPEED };
static Input input = IN_NONE;

// ---- position stream state
static int targetPos = 0;
static bool posPending = false;
static uint32_t lastPosArrival = 0;
static float emaInterval = 100.0f;      // ms between app position updates (Lovense streams ~10 Hz)
static uint32_t lastPosSend = 0;
static int lastSentPos = -1;
static uint32_t posSent = 0;
static bool parked = true;              // last move was sent with stop_on_target = true

// ---- HSP (Handy Streaming Protocol) buffered playback - posMode 0
static bool hspReady = false, hspPlaying = false;
static uint32_t hspT0 = 0, hspLastEmit = 0, hspLastSync = 0, hspStreamId = 0;
static int32_t hspLastT = -100000;
static int hspLastX = -1;
// ---- posMode 0: ESP32-side smoothing. App points are buffered with their arrival time and
// re-sampled at a fixed rate, smoothDelay ms behind live, then sent as short HDSP moves.
struct TPoint { uint32_t t; int x; };
static const int QN = 48;
static TPoint q[QN];
static int qHead = 0, qCount = 0;
static uint32_t smLastTick = 0;
static int smLastX = -1;
static bool smParked = true;
static TPoint& qAt(int i) { return q[(qHead + i) % QN]; }        // i = 0 oldest
static void qPush(uint32_t t, int x) {
  if (qCount && qAt(qCount - 1).t == t) { qAt(qCount - 1).x = x; return; }
  if (qCount == QN) { qHead = (qHead + 1) % QN; qCount--; }
  q[(qHead + qCount) % QN] = {t, x};
  qCount++;
}
static void qClear() { qCount = 0; smLastX = -1; smParked = true; }

static void hspReset() { hspReady = false; hspPlaying = false; hspLastT = -100000; hspLastX = -1; }

// ---- speed mode state
static int speedLvl = 0;                // 0..20
static int lenLvl = 20;                 // 1..20 (Solace stroke length)
static int appLo = 0, appHi = 100;      // SetStroke window
static bool speedDirty = false;
static bool hampOn = false;
static float appliedVel = -1, appliedZlo = -1, appliedZhi = -1;
static bool velChecked = false;

static uint32_t modeRetryAt = 0;

// ---- FW3 software oscillator (legacy protocol has no HAMP)
static bool oscOn = false, oscUp = true;
static uint32_t oscNextAt = 0;
static bool wasReady = false;

// ---- demo generator
static int demoKind = 0;                // 0 off, 1 pos, 2 speed
static uint32_t demoT0 = 0, demoNext = 0;

int strokeLo() { return appLo; }
int strokeHi() { return appHi; }

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// ------------------------------------------------------------------ input events
void onPosition(int pos) {
  pos = clampi(pos, 0, 100);
  uint32_t now = millis();
  if (lastPosArrival && now - lastPosArrival < 1500) {
    float dt = clampf((float)(now - lastPosArrival), 20.0f, (float)cfg.maxDur);
    emaInterval = emaInterval * 0.7f + dt * 0.3f;
  }
  if (qCount) {
    TPoint last = qAt(qCount - 1);
    uint32_t gap = now - last.t;
    if (gap > (uint32_t)max(3.0f * emaInterval, 400.0f)) {
      // after a pause: hold the old position until one interval before the new point
      uint32_t hold = now - (uint32_t)min((float)gap / 2, emaInterval);
      if (hold > last.t) qPush(hold, last.x);
    }
  }
  qPush(now, pos);
  lastPosArrival = now;
  targetPos = pos;
  posPending = true;
  input = IN_POS;
}

void onSpeed(int speed, int len) {
  speedLvl = clampi(speed, 0, 20);
  if (len > 0) lenLvl = clampi(len, 1, 20);
  speedDirty = true;
  if (speedLvl > 0) { input = IN_SPEED; posPending = false; qClear(); }
}

void onStroke(int lo, int hi) {
  lo = clampi(lo, 0, 100); hi = clampi(hi, 0, 100);
  if (lo > hi) { int t = lo; lo = hi; hi = t; }
  appLo = lo; appHi = hi;
  speedDirty = true;
}

void stopAll(const char* why) {
  bool active = posPending || hampOn || oscOn || input != IN_NONE || demoKind;
  posPending = false;
  qClear();
  speedLvl = 0;
  speedDirty = false;
  demoKind = 0;
  input = IN_NONE;
  if (Handy::ready()) {
    if (Handy::mode() == Handy::MODE_HAMP) Handy::send(Handy::REQ_HAMP_STOP);
    else if (Handy::mode() == Handy::MODE_HSP) { Handy::send(Handy::REQ_HSP_STOP); hspReset(); }
    else if (Handy::mode() == Handy::MODE_HDSP) Handy::send(Handy::REQ_HDSP_STOP);
  }
  hampOn = false;
  oscOn = false;
  if (active) Serial.printf("[MOTION] stop (%s)\n", why);
}

// ------------------------------------------------------------------ mapping
static float mapPos(int p) {
  if (cfg.invert) p = 100 - p;
  int lo = min(cfg.strokeMin, cfg.strokeMax), hi = max(cfg.strokeMin, cfg.strokeMax);
  return (lo + p * (hi - lo) / 100.0f) / 100.0f;
}

static void computeZone(float& zlo, float& zhi) {
  float wlo = appLo / 100.0f, whi = appHi / 100.0f;
  float span = (whi - wlo) * lenLvl / 20.0f;
  if (cfg.hampAnchor == 1) { float mid = (wlo + whi) / 2; zlo = mid - span / 2; zhi = mid + span / 2; }
  else if (cfg.hampAnchor == 2) { zlo = wlo; zhi = wlo + span; }
  else { zhi = whi; zlo = whi - span; }
  float blo = min(cfg.strokeMin, cfg.strokeMax) / 100.0f, bhi = max(cfg.strokeMin, cfg.strokeMax) / 100.0f;
  zlo = blo + zlo * (bhi - blo);
  zhi = blo + zhi * (bhi - blo);
  if (cfg.invert) { float t = 1.0f - zhi; zhi = 1.0f - zlo; zlo = t; }
  if (zhi - zlo < 0.02f) zhi = min(1.0f, zlo + 0.02f);
  zlo = clampf(zlo, 0, 1); zhi = clampf(zhi, 0, 1);
}

static float computeVel() {
  float pct = cfg.velMin + (speedLvl - 1) * (cfg.velMax - cfg.velMin) / 19.0f;
  return pct * cfg.velScale / 100.0f;
}

static bool ensureMode(int m) {
  if (Handy::mode() == m) return true;
  if ((int32_t)(millis() - modeRetryAt) < 0) return false;
  bool ok = Handy::setMode(m);
  if (!ok) modeRetryAt = millis() + 1000;
  if (ok) { appliedVel = appliedZlo = appliedZhi = -1; hampOn = false; lastSentPos = -1; hspReset(); smLastX = -1; smParked = true; }
  return ok;
}

static void smoothLoop(uint32_t now) {
  if (input != IN_POS || !qCount) return;
  if (now - smLastTick < (uint32_t)cfg.minGap) return;
  if (!ensureMode(Handy::MODE_HDSP)) return;
  posPending = false;
  smLastTick = now;
  uint32_t step = (uint32_t)cfg.minGap;
  // Overlapping commands: aim smoothLead steps ahead and take that long to get there. The next
  // command (one step later) replaces this one mid-way, so the Handy never completes a segment
  // and never decelerates mid-glide. Only the final "park" lets it settle.
  uint32_t lead = step * (uint32_t)cfg.smoothLead;
  uint32_t playT = now - (uint32_t)cfg.smoothDelay + lead;   // where we want to be after "lead" ms
  // drop points we are completely past (keep one before playT for interpolation)
  while (qCount >= 2 && qAt(1).t <= playT) { qHead = (qHead + 1) % QN; qCount--; }
  int x; bool atEnd;
  if (playT <= qAt(0).t) { x = qAt(0).x; atEnd = qCount == 1; }
  else if (qCount == 1) { x = qAt(0).x; atEnd = true; }
  else {
    TPoint a = qAt(0), b = qAt(1);
    float f = (float)(playT - a.t) / (float)(b.t - a.t);
    x = (int)(a.x + (b.x - a.x) * f + 0.5f);
    atEnd = false;
  }
  if (playT < qAt(0).t && smLastX < 0) return;               // buffer not filled yet
  bool same = x == smLastX;
  if (same && (smParked || !atEnd)) return;                  // nothing new to do
  bool stop = atEnd && cfg.stopMode != 0;                    // stream ran dry: park on the last point
  if (cfg.stopMode == 1) stop = true;
  float xp = mapPos(x);
  PbWriter w; w.f32(1, xp); w.u32(2, lead); w.boolean(3, stop);
  Handy::send(Handy::REQ_HDSP_XP_T_SET, &w);
  smLastX = x; smParked = stop; lastSentPos = x; posSent++;
  if (cfg.debug >= 2) Serial.printf("[MOTION] smooth x=%d xp=%.3f%s (q=%d)\n", x, xp, stop ? " park" : "", qCount);
}

static bool ensureHsp() {
  if (Handy::mode() == Handy::MODE_HSP && hspReady) return true;
  if (!ensureMode(Handy::MODE_HSP)) return false;
  PbWriter su; su.u32(1, ++hspStreamId);
  if (!Handy::call(Handy::REQ_HSP_SETUP, &su, 800)) { modeRetryAt = millis() + 1000; return false; }
  hspReset();
  hspReady = true;
  return true;
}

// Position (0..100 from the app) -> HSP x (0..100 % of the Handy's stroke), after invert/strokeMin/Max.
static int mapPct(int p) { return (int)(mapPos(p) * 100.0f + 0.5f); }

static void hspAddPoint(PbWriter& add, int32_t t, int x) {
  PbWriter pt; pt.u32(1, (uint32_t)t); pt.u32(2, (uint32_t)x);   // Point{ t = 1, x = 2 }
  add.sub(1, &pt);                                                // repeated points = 1
}

// Buffered streaming: every app point is timestamped on arrival and scheduled hspDelay ms in
// the future on the Handy's own playback clock, so the Handy interpolates smoothly between
// points no matter how bursty the app's updates are.
static void hspLoop(uint32_t now) {
  if (Handy::mode() != Handy::MODE_HSP) hspReady = false;
  if (!(input == IN_POS && posPending && now - hspLastEmit >= (uint32_t)cfg.minGap)) {
    if (hspPlaying && now - hspLastSync > 5000) {          // keep the Handy's clock locked to ours
      hspLastSync = now;
      PbWriter ts; ts.i32(1, (int32_t)(now - hspT0)); ts.f32(3, 0.5f);
      Handy::send(Handy::REQ_HSP_CURRENT_TIME_SET, &ts);
    }
    return;
  }
  if (!ensureHsp()) return;
  posPending = false;
  if (!hspPlaying) hspT0 = now;
  int32_t tNow = (int32_t)(now - hspT0);
  int32_t t = tNow + cfg.hspDelay;
  if (t <= hspLastT) t = hspLastT + 10;
  int x = mapPct(targetPos);

  PbWriter add;
  // After a pause, pin the old position just ahead of "now" so the Handy does not leap
  // straight toward the new point (it would otherwise interpolate across the whole gap).
  if (hspLastX >= 0 && t - hspLastT > max(3.0f * emaInterval, 400.0f)) {
    int32_t th = max(tNow + 20, hspLastT + 5);
    if (th < t) hspAddPoint(add, th, hspLastX);
  }
  hspAddPoint(add, t, x);
  Handy::send(Handy::REQ_HSP_ADD, &add);

  if (!hspPlaying) {
    PbWriter play;
    play.f32(3, 1.0f);                 // playback_rate 1.0 (must be set - proto3 default is 0)
    // start_time 0, no loop, pause_on_starving false: the clock keeps running while idle
    Handy::send(Handy::REQ_HSP_PLAY, &play);
    // The Handy's playback clock does not start at 0 by itself (seen: ~9.6e8 ms), so force it
    // onto our stream clock (filter 1.0 = set exactly). Points are stamped on this clock.
    PbWriter ts; ts.i32(1, tNow); ts.f32(3, 1.0f);
    Handy::send(Handy::REQ_HSP_CURRENT_TIME_SET, &ts);
    hspPlaying = true;
    hspLastSync = now;
    if (cfg.debug >= 1) Serial.println("[MOTION] HSP stream started (smooth buffered position mode)");
  }
  hspLastT = t; hspLastX = x; hspLastEmit = now; lastSentPos = targetPos; posSent++;
  if (cfg.debug >= 2) Serial.printf("[MOTION] hsp point t=%d x=%d\n", (int)t, x);
}

// ------------------------------------------------------------------ demo generator
void demo(const String& kind) {
  if (kind == "pos") { demoKind = 1; Serial.println("[DEMO] position sweep, 10 Hz, 12 s (like Solace Pro)"); }
  else if (kind == "speed") { demoKind = 2; Serial.println("[DEMO] speed steps 5 / 12 / 20, 4 s each"); }
  else { stopAll("demo stop"); return; }
  demoT0 = millis(); demoNext = 0;
}

static void demoLoop() {
  if (!demoKind) return;
  uint32_t t = millis() - demoT0;
  if (demoKind == 1) {
    if (t > 12000) { Serial.println("[DEMO] done"); demoKind = 0; return; }
    if (millis() >= demoNext) {
      demoNext = millis() + 100;
      float ph = (t % 2000) / 2000.0f;                 // one full stroke every 2 s
      int p = (int)(50 - 50 * cosf(ph * 2 * PI) + 0.5f);
      onPosition(p);
    }
  } else if (demoKind == 2) {
    int step = t / 4000;
    static int lastStep = -1;
    if (t < 50) lastStep = -1;
    if (step != lastStep) {
      lastStep = step;
      int lv[] = {5, 12, 20, 0};
      if (step > 3) { demoKind = 0; Serial.println("[DEMO] done"); return; }
      Serial.printf("[DEMO] speed %d\n", lv[step]);
      onSpeed(lv[step], -1);
    }
  }
}

// ------------------------------------------------------------------ main loop
void loop() {
  demoLoop();
  bool rdy = Handy::ready();
  if (!rdy) {
    if (wasReady) { hspReset(); hampOn = false; appliedVel = appliedZlo = appliedZhi = -1; velChecked = false; lastSentPos = -1; }
    wasReady = false;
    return;
  }
  if (!wasReady) { wasReady = true; speedDirty = speedLvl > 0; }
  uint32_t now = millis();

  // ---- position stream -> HSP buffered playback (FW4, posMode 0)
  bool useSmooth = !Handy::isFw3() && cfg.posMode == 0;
  bool useHsp = !Handy::isFw3() && cfg.posMode == 2;
  if (useHsp) hspLoop(now);
  if (useSmooth) smoothLoop(now);
  useHsp = useHsp || useSmooth;      // both replace the direct path below

  // ---- position stream -> HDSP xp + duration (posMode 1, and FW3)
  if (!useHsp && input == IN_POS && posPending && now - lastPosSend >= (uint32_t)cfg.minGap &&
      ensureMode(Handy::MODE_HDSP)) {
    posPending = false;
  }
  // Send a new point, or "park" on the current one once the app stops moving the slider.
  //   stop_on_target = false keeps the slider flowing between stream points, but the Handy then
  //   keeps travelling past the last target until it hits an end stop. So when the stream holds
  //   still (same value repeated, or no new point for 1.5x the usual interval) we resend the
  //   target once with stop_on_target = true.
  bool holding = targetPos == lastSentPos && !parked &&
                 (now - lastPosArrival > (uint32_t)(emaInterval * 1.5f) || !posPending);
  bool fresh = targetPos != lastSentPos;
  if (!useHsp && input == IN_POS && !posPending && (Handy::mode() == Handy::MODE_HDSP || Handy::isFw3()) &&
      now - lastPosSend >= (uint32_t)cfg.minGap && (fresh || (holding && cfg.stopMode == 2))) {
    float xp = mapPos(targetPos);
    uint32_t t = (uint32_t)clampf(emaInterval * cfg.durScale / 100.0f, (float)cfg.minGap, (float)cfg.maxDur);
    bool stop = cfg.stopMode == 1 || (cfg.stopMode == 2 && !fresh);
    PbWriter w;
    w.f32(1, xp);          // xp: 0..1 within the Handy's stroke setting
    w.u32(2, t);           // t: ms to get there
    w.boolean(3, stop);    // stop_on_target
    if (Handy::isFw3()) Handy::linear(xp, t);
    else Handy::send(Handy::REQ_HDSP_XP_T_SET, &w);
    lastSentPos = targetPos;
    lastPosSend = now;
    parked = stop;
    posSent++;
    if (cfg.debug >= 2) Serial.printf("[MOTION] pos %d -> xp %.3f in %u ms%s\n", targetPos, xp, t, stop ? " (park)" : "");
  }

  // ---- speed mode on FW3: generate the oscillation ourselves
  if (Handy::isFw3()) {
    if (speedDirty) {
      speedDirty = false;
      bool want = input == IN_SPEED && speedLvl > 0;
      if (want && !oscOn) oscNextAt = now;
      if (!want && oscOn && cfg.debug >= 1) Serial.println("[MOTION] speed 0 -> oscillator stop");
      oscOn = want;
    }
    if (oscOn && input == IN_SPEED && (int32_t)(now - oscNextAt) >= 0) {
      float zlo, zhi; computeZone(zlo, zhi);
      float pct = max(1.0f, cfg.velMin + (speedLvl - 1) * (cfg.velMax - cfg.velMin) / 19.0f);
      // ~250 ms for a full-length stroke at 100 % speed
      uint32_t half = (uint32_t)max(120.0f, (zhi - zlo) * 250.0f * 100.0f / pct);
      float target = oscUp ? zhi : zlo;
      Handy::linear(target, half);
      oscUp = !oscUp;
      oscNextAt = now + half;
      if (cfg.debug >= 2) Serial.printf("[MOTION] osc -> %.2f in %u ms\n", target, half);
    }
    if (input != IN_SPEED) oscOn = false;
    return;
  }

  // ---- speed mode -> HAMP
  if (speedDirty && (input == IN_SPEED || speedLvl == 0)) {
    speedDirty = false;
    if (speedLvl == 0) {
      if (hampOn) {
        Handy::send(Handy::REQ_HAMP_STOP);
        hampOn = false;
        if (cfg.debug >= 1) Serial.println("[MOTION] speed 0 -> HAMP stop");
      }
    } else {
      if (!ensureMode(Handy::MODE_HAMP)) { speedDirty = true; return; }
      float zlo, zhi; computeZone(zlo, zhi);
      if (fabsf(zlo - appliedZlo) > 0.004f || fabsf(zhi - appliedZhi) > 0.004f) {
        PbWriter z; z.f32(1, zlo); z.f32(2, zhi);
        Handy::send(Handy::REQ_HAMP_ZONE_SET, &z);
        appliedZlo = zlo; appliedZhi = zhi;
      }
      float vel = computeVel();
      if (fabsf(vel - appliedVel) > 0.0001f) {
        PbWriter v; v.f32(1, vel);
        if (!velChecked) {
          Handy::Result r;
          if (Handy::call(Handy::REQ_HAMP_VELOCITY_SET, &v, 800, &r)) {
            velChecked = true;
            float rep = r.f[2];
            if (vel > 1.5f && rep > 0 && rep <= 1.0001f)
              Serial.printf("[MOTION] WARNING: sent velocity %.1f but Handy reports %.3f - it expects 0..1. Run: !set velScale 1\n", vel, rep);
            else if (cfg.debug >= 1)
              Serial.printf("[MOTION] velocity check: sent %.3f, Handy reports %.3f\n", vel, rep);
          }
        } else {
          Handy::send(Handy::REQ_HAMP_VELOCITY_SET, &v);
        }
        appliedVel = vel;
      }
      if (!hampOn) { Handy::send(Handy::REQ_HAMP_START); hampOn = true; }
      if (cfg.debug >= 1)
        Serial.printf("[MOTION] speed %d len %d -> HAMP vel %.2f zone %.2f..%.2f\n", speedLvl, lenLvl, vel, zlo, zhi);
    }
  }

  if (cfg.idleStop > 0 && hampOn && now - Lovense::lastCommandMs() > (uint32_t)cfg.idleStop && !demoKind)
    stopAll("app silent (idleStop)");
}

String status() {
  char b[200];
  snprintf(b, sizeof(b), "input=%s pos=%d interval=%.0fms sent=%u | speed=%d len=%d window=%d..%d hamp=%s vel=%.2f proto=%s",
           input == IN_POS ? "POSITION" : input == IN_SPEED ? "SPEED" : "none", targetPos, emaInterval, posSent,
           speedLvl, lenLvl, appLo, appHi, hampOn || oscOn ? "on" : "off", appliedVel,
           Handy::isFw3() ? "FW3" : "FW4");
  return String(b);
}

}  // namespace Motion
