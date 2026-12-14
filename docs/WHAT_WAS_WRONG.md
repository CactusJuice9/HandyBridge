# Why the earlier bridge never moved right — and what fixed it

The first attempt (several sketches, never published) connected to both the Handy and the
Lovense app, but motion was "never right". Rebuilding from scratch and testing on real hardware
(Handy 1, firmware 4, Lovense Remote on Android) turned up these problems, roughly in order of
impact. Each is now fixed in HandyBridge.

## 1. Speed mode always ran flat out — wrong velocity units
The Handy's HAMP velocity is **0..1**. The old code sent **0..100**. The Handy clamps anything
above 1.0, so every Lovense speed level (1–20) ran at maximum speed.
*Verified:* sending 28.9 → the Handy reported back velocity 1.000; sending 0.29 → slow stroke.
*Fix:* `velScale` = 1, and the bridge reads back the reported velocity once per connection and
warns if it looks clamped.

## 2. Position mode jerked — every app point sent as "full speed to X"
The Solace Pro slider arrives as `FSetSite:<0‑100>`, about every 90–120 ms but very irregularly
(bursts of 6–8 in the same millisecond, gaps of 200–400 ms). The old code sent each point as
`HdspXpVp` with velocity 1.0 — dash to the target at full speed, stop, wait. Result: stutter.

What was tried, in order:

| Attempt | Result on hardware |
|---|---|
| `HdspXpT` (position + duration = measured interval), `stop_on_target=false` | Smoother, but holding the slider at 25 % still ran the full range |
| + "park" command when the stream holds | Holding fixed, still stuttered on bursts |
| HSP (Handy Streaming Protocol, device-side buffer) | Handy accepted points but its playback clock never lined up with ours — motion lurched, then stopped. Left as experimental `posMode 2` |
| **ESP32-side buffer + resample to 20 Hz**, 250 ms behind live | Smooth on demo sweeps; app moves still overshot |
| + **overlapping moves** (aim 3 steps / 150 ms ahead, replaced every 50 ms) | No mid-glide slowdowns |
| + **`stop_on_target=true` on every move** | No overshoot / snap-back. Final. |

Key insight: with `stop_on_target=false` the Handy **keeps moving past the target** until the next
command or an end stop. That is why "full up/down looked fine" (the end stops hide it) but any
position in between overshot or drifted to an end.

## 3. Connecting to the Handy took many retries — timeout units
NimBLE-Arduino 2.x changed `setConnectTimeout()` from seconds to **milliseconds**. The old
`setConnectTimeout(10)` allowed 10 ms, so most attempts "failed" and were retried.
*Fix:* 8000 ms.

## 4. Invented Bluetooth UUIDs for "legacy" Handy firmware
The FW3 service/characteristic UUIDs in the old config did not exist on any Handy. Real FW3
Bluetooth ("legacy mode") is `1775244d-…` with a `handyplug` protobuf (`LinearCmd`), as used by
buttplug.io. HandyBridge auto-detects FW4 vs FW3 on connect.

## 5. The Lovense app rejected the emulated toy
Two separate causes, found by logging the app's handshake (`!lvlog`):

* **Wrong answers to unknown commands.** After `DeviceType;` the app asks `GetCap`, `GetParts`,
  `BurstMode`, `UpdateVer`, `HeatS`, `DeviceInfo`, … Real toys answer unsupported commands with
  `unkown,<command>;` (Lovense's spelling). Answering `OK` or `ERR` is wrong.
* **Server-side toy ID check.** The app sends the reported ID to Lovense's servers. A made-up ID
  → *"Unknown Toy — please contact customer support"* and disconnect ~0.3 s later.
  The public example ID from the lovesense-py docs (now the default) works, as does the ID of a
  Lovense toy you own (`!set lvId`).

## 6. "Please update the firmware" nag
The app compares the reported firmware number with the newest one it knows. Reporting `999`
(`lvFw`) stops the prompt.

## 7. Smaller issues
* Bluetooth callbacks wrote to shared `std::queue<String>`s from the NimBLE task and the Arduino
  loop at once (data race). Now FreeRTOS queues; all logic runs in `loop()`.
* Config comments had the Handy's write/notify characteristics swapped (the code itself used
  them correctly: write `…5032…`, notify `…5410…`).
* `delay()` calls inside the motion path blocked everything else.
* The ESP32's reported Bluetooth address didn't match the one it advertised (base MAC +2).
* Flashing needed the BOOT button every time: that board has no auto-reset circuit. HandyBridge
  updates itself over the serial console (`tools/hlb.py flash`) after one initial flash.
