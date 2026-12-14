#pragma once
// =====================================================================
//  Handy <-> Lovense Bridge  -  compile-time constants and defaults
//  Every "DEF_" value is only a factory default. All of them can be
//  changed at runtime over the serial console (!set <key> <value>) and
//  are stored in flash (NVS), so you never need to edit this file.
//
//  NOTE: no personal identifiers live in this file. By default the
//  bridge reports the ESP32's own Bluetooth address to the Lovense app.
// =====================================================================

#define BRIDGE_VERSION "1.0.0"

// ---------------- Lovense emulation (phone side) ----------------
// Advertised Bluetooth name. VERIFIED: the Lovense app finds the bridge by its service UUID,
// so the name does not need to start with "LVS-".
#define DEF_LV_NAME   "HandyBridge"
// Lovense device-type code returned to "DeviceType;".
//   BA = Solace Pro (position stream + speed mode)
//   H  = Solace     (speed + stroke length only)
#define DEF_LV_TYPE   "BA"
// Firmware version field of the DeviceType reply. VERIFIED: a high number stops the app's
// "please update the firmware" prompt (it only offers updates newer than this).
#define DEF_LV_FW     "999"
// Toy ID reported in the DeviceType reply. The Lovense app checks it with Lovense's servers;
// made-up IDs are rejected ("Unknown Toy"). Default: the public example ID from the
// lovesense-py protocol docs (github.com/qdot/lovesense-py, docs/protocol.rst), which the
// server accepted in testing. If it is ever rejected, set the ID of a Lovense toy you own.
#define DEF_LV_ID     "0082059AD3BD"
// Lovense GATT service. RX (app writes) = ...0002..., TX (notify) = ...0003...
// This is the generic Lovense service UUID used by many current toys.
#define DEF_LV_SVC    "50300001-0023-4bd4-bbd5-a6920e4c5653"

// ---------------- The Handy, firmware 4 (device side) ----------------
// Source: buttplug.io device config "thehandy-v3" + Handy hdy_rpc protobuf.
#define HANDY_SVC_UUID  "77834d26-40f7-11ee-be56-0242ac120002"
#define HANDY_CMD_UUID  "77835032-40f7-11ee-be56-0242ac120002"  // we WRITE requests here
#define HANDY_EVT_UUID  "77835410-40f7-11ee-be56-0242ac120002"  // Handy NOTIFIES responses here
#define HANDY_NAME_PREFIX "OHD_"   // FW4 advertises as OHD_hw<model>_<id>

// ---------------- The Handy, firmware 3 Bluetooth ("handyplug" protobuf) ----------------
// Source: buttplug.io device config "thehandy". Position + duration only (no HAMP).
#define HANDY3_SVC_UUID "1775244d-6b43-439b-877c-060f2d9bed07"
#define HANDY3_CMD_UUID "1775ff55-6b43-439b-877c-060f2d9bed07"  // we WRITE handyplug Payloads here

// ---------------- Motion defaults ----------------
#define DEF_STROKE_MIN   0     // % of travel used as the bottom of the Lovense range
#define DEF_STROKE_MAX   100   // % of travel used as the top
#define DEF_INVERT       0     // 1 = flip direction
#define DEF_DUR_SCALE    100   // % multiplier on the move duration sent per position point
#define DEF_MIN_GAP_MS   50    // minimum spacing between position commands (20 Hz)
#define DEF_MAX_DUR_MS   600   // longest single move we will request
#define DEF_VEL_MIN      10    // HAMP speed % at Lovense speed 1
#define DEF_VEL_MAX      100   // HAMP speed % at Lovense speed 20
#define DEF_VEL_SCALE    1     // HAMP velocity units. VERIFIED on hardware: the Handy wants 0..1 (100 = 0..100 is clamped to max)
#define DEF_HAMP_ANCHOR  0     // stroke-length anchor for Solace speed mode: 0=top 1=center 2=bottom
#define DEF_IDLE_STOP_MS 0     // stop HAMP if the app goes silent this long (0 = never)
#define DEF_DEBUG        1     // 0 quiet, 1 normal, 2 verbose (every packet)

#ifdef LED_BUILTIN
#define DEF_LED_PIN LED_BUILTIN
#else
#define DEF_LED_PIN -1
#endif
