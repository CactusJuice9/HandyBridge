# Protocol reference

Everything here was either verified on hardware with HandyBridge (marked ✔) or taken from the
sources credited in the README (marked ⓢ).

## 1. Lovense toy side (what the bridge emulates)

### GATT
| | UUID |
|---|---|
| Service | `50300001-0023-4bd4-bbd5-a6920e4c5653` ✔ (any `xxxx0001-0023-…` Lovense service) |
| RX — app writes commands | `50300002-…` (write / write-without-response) |
| TX — toy notifies replies | `50300003-…` (notify) |

The app finds the toy by service UUID; the advertised name can be anything ✔.

### Framing
ASCII `Command[:arg…][,tag];`. One or more commands per write. Non-motion commands may carry a
`,tag` (e.g. `Battery,1;`) which the reply must echo before the `;` (`100,1;`) ✔ⓢ.

### Handshake seen from Lovense Remote (Android) ✔
```
-> DeviceType            <- BA:999:A1B2C3D4E5F6;      (type : firmware : 12-hex toy ID)
-> GetCap,1              <- unkown,GetCap,1;
-> GetParts,1            <- unkown,GetParts,1;
-> BurstMode,1           <- unkown,BurstMode,1;
-> GetPoint,2            <- unkown,GetPoint,2;
-> AutoTime,1            <- unkown,AutoTime,1;
-> UpdateVer,1           <- unkown,UpdateVer,1;
-> HeatS,2 / Heat:0,1    <- unkown,...
-> DeviceInfo,1          <- unkown,DeviceInfo,1;
-> GetR:4,1              <- unkown,GetR:4,1;
-> GetLight,1            <- Light:1,1;
-> GetAS,1               <- AutoSwith:0:0,1;
-> GetStroke,1           <- Stroke:0:100,1;
-> Light:on,1 / AutoSwith:On:On   <- unkown,...
-> Battery,1 (every 10 s) <- 100,1;
```
* Unsupported commands must be answered `unkown,<command as received>;` ✔ⓢ.
* After `DeviceType` the app checks the toy ID with Lovense's servers; unknown IDs → "Unknown Toy"
  and disconnect (reason 531) ✔. The ID of a toy you own passes ✔.
* Firmware number in `DeviceType` below the latest known → "update firmware" prompt; `999` stops it ✔.

### Motion commands (Solace Pro, type `BA`) ✔
| Command | Meaning | Bridge action |
|---|---|---|
| `FSetSite:<0‑100>;` | absolute position, streamed ~90–120 ms while the slider moves; silent when still | buffered → smoothed HDSP moves |
| `Thrusting:<0‑20>;` | speed mode level, streamed every ~120 ms | HAMP velocity |
| `SetStroke:<min>:<max>,1;` | stroke window 0‑100 | HAMP zone |
| `Mply:<speed>:<len>;` | Solace (type `H`) speed + stroke length (0‑20) ⓢ | HAMP velocity + zone |
| `Vibrate:<0‑20>;` | generic | treated as speed |
| `PowerOff;` | | stop |

Type codes: `BA` Solace Pro, `H` Solace ⓢ.

## 2. The Handy, firmware 4 Bluetooth ("hdy_rpc") ✔

Advertises as `OHD_hw<model>_<id>` (e.g. `OHD_hw0_0123456789ab`; hw0 = Handy 1).

| | UUID |
|---|---|
| Service | `77834d26-40f7-11ee-be56-0242ac120002` |
| Write requests | `77835032-40f7-11ee-be56-0242ac120002` (write with response) |
| Notify responses/events | `77835410-40f7-11ee-be56-0242ac120002` |

No pairing needed ✔. MTU 247 negotiated ✔.

### Framing (protobuf, proto3)
```
RpcMessage { MessageType type = 1;  oneof { Request request = 2; Response response = 4; Notification notification = 5; } }
Request    { oneof params { <RequestX> = <field number below> }  uint32 id = 2; }
Response   { uint32 id = 1;  Error error = 2;  oneof result { <ResponseX> = same field number } }
Error      { int32 code = 1; string message = 2; }
```
Type: 1 request, 3 response, 4 notification. Empty request messages must still be encoded
(zero-length field) to select the oneof.

### Requests used
| Field | Request | Payload |
|---|---|---|
| 700 / 701 | ModeGet / ModeSet | `mode = 1`: 0 HAMP, 2 HDSP, 4 HSP, 7 IDLE … |
| 710 | BatteryGet | — (Handy 1: error 262 "Not supported" ✔) |
| 720 / 721 | HampStart / HampStop | — |
| 723 | HampVelocitySet | `float velocity = 1` **0..1** ✔ (above 1 is clamped) |
| 725 | HampZoneSet | `float min = 1, max = 2` (0..1) |
| 744 | HdspXpTSet | `float xp = 1` (0..1), `uint32 t = 2` (ms), `bool stop_on_target = 3` |
| 746 | HdspStop | — |
| 860–868 | HSP setup/add/play/stop/time | see buttplug `messages.proto` |

Responses to HAMP requests carry `HampState { play_state = 1, velocity = 2, min = 4, max = 5 }`.

`stop_on_target = false` means: reach `xp` in `t` ms **and keep moving** ✔ — the slider overshoots
unless another command arrives. HandyBridge uses `true` plus overlapping commands.

## 3. The Handy, firmware 3 / legacy Bluetooth ("handyplug") ⓢ

Advertises as `The Handy`. Service `1775244d-6b43-439b-877c-060f2d9bed07`, write
`1775ff55-6b43-439b-877c-060f2d9bed07`.
```
Payload   { repeated Message messages = 1; }
Message   { oneof { Ping ping = 102; LinearCmd linear_cmd = 403; } }
LinearCmd { uint32 id = 1; uint32 device_index = 2; repeated Vector vectors = 3; }
Vector    { uint32 index = 1; uint32 duration = 2; double position = 3; }   // position 0..1
```
Position + duration only (no built-in oscillation), so HandyBridge generates speed mode itself.
Seen on hardware ✔ (a Handy in legacy mode), motion untested.

## 4. Bridge serial firmware update
```
host -> !ota <size> <md5hex> [baud]
dev  -> OTA READY <chunk>                 (chunk = 4096)
host -> <chunk bytes>          dev -> OTA ACK <total>      (repeat)
dev  -> OTA OK rebooting   |   OTA ERR <reason>
```
Requires an OTA-capable partition table (`!parts`).
