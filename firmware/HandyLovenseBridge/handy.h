#pragma once
// The Handy (firmware 4) Bluetooth client: scanning, connecting and the hdy_rpc protobuf protocol.
#include <Arduino.h>
#include "pb.h"

namespace Handy {

enum State { ST_IDLE, ST_SCANNING, ST_CONNECTING, ST_READY };

// hdy_rpc Mode enum
enum Mode {
  MODE_UNKNOWN = -1, MODE_HAMP = 0, MODE_HSSP = 1, MODE_HDSP = 2, MODE_MAINTENANCE = 3,
  MODE_HSP = 4, MODE_OTA = 5, MODE_BUTTON = 6, MODE_IDLE = 7, MODE_HVP = 8, MODE_HRPP = 9, MODE_DISABLED = 10
};

// hdy_rpc Request field numbers (oneof params)
enum Req : uint32_t {
  REQ_MODE_GET = 700, REQ_MODE_SET = 701, REQ_BATTERY_GET = 710, REQ_CAPABILITIES_GET = 713,
  REQ_STOP_CURRENT_MODE = 715,
  REQ_HAMP_START = 720, REQ_HAMP_STOP = 721, REQ_HAMP_VELOCITY_SET = 723, REQ_HAMP_STATE_GET = 724,
  REQ_HAMP_ZONE_SET = 725,
  REQ_HDSP_XP_VP_SET = 742, REQ_HDSP_XP_T_SET = 744, REQ_HDSP_STOP = 746,
  REQ_SLIDER_STROKE_GET = 840, REQ_SLIDER_STROKE_SET = 841,
  REQ_HSP_SETUP = 860, REQ_HSP_ADD = 861, REQ_HSP_FLUSH = 862, REQ_HSP_PLAY = 863, REQ_HSP_STOP = 864,
  REQ_HSP_STATE_GET = 867, REQ_HSP_CURRENT_TIME_SET = 868,
};

struct Result {
  bool gotResponse = false;
  bool isError = false;
  int32_t errCode = 0;
  char errMsg[64] = {0};
  uint32_t field = 0;   // which result field the response carried
  float f[6] = {0};     // decoded floats/ints of the inner state message, indexed by field number
};

void begin();
void loop();

State state();
const char* stateName();
bool ready();
int mode();
const char* modeName(int m);
int battery();          // -1 unknown
String address();
String name();
float hampVelocity();   // last velocity the Handy reported
bool hampRunning();

// Fire-and-forget request (write-with-response at the GATT level). Returns request id, 0 on failure.
uint32_t send(uint32_t field, const PbWriter* params = nullptr);
// Request and wait for the matching RPC response.
bool call(uint32_t field, const PbWriter* params, uint32_t timeoutMs, Result* out = nullptr);

bool setMode(int m);

// Which Bluetooth protocol the connected Handy speaks.
//   false = FW4 hdy_rpc (HAMP/HDSP/...)   true = FW3 handyplug (LinearCmd only)
bool isFw3();
// FW3: move to pos (0..1) over durMs. Returns false if not sent.
bool linear(float pos, uint32_t durMs);
void disconnect();
void forgetAndRescan();
void printSeen();

}  // namespace Handy
