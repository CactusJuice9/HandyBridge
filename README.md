# HandyBridge — The Handy ⇄ Lovense Remote bridge (ESP32)

Control **The Handy** (firmware 4, Bluetooth) from the **Lovense Remote** app — locally or through
Lovense long-distance / remote control — by letting a $5 ESP32 pretend to be a Lovense
**Solace Pro** stroker.

```
 Lovense Remote app            ESP32 "HandyBridge"                       The Handy
 (phone, or partner  --BLE-->  [ Lovense toy emulation | Handy client ]  --BLE-->  FW4
  via Lovense servers)          Solace Pro protocol       hdy_rpc protobuf
```

by **CactusJuice** · MIT license

---

## Status

| Part | State |
|---|---|
| Handy 1, firmware 4, Bluetooth | **Tested** (speed mode + position mode) |
| Handy 2 / other FW4 models | Should work (same protocol) — untested |
| Handy in *legacy* Bluetooth mode (FW3 protocol) | Implemented, **untested** |
| Lovense Remote (Android), Solace Pro position slider | **Tested** — smooth, tracks and holds position |
| Lovense Remote speed + stroke range ("classic") mode | **Tested** |
| ESP32 (classic), ESP32‑S3, ESP32‑C3 | Builds for all; tested on classic ESP32 (CP2102) |

## What you need

* An ESP32 dev board with Bluetooth (classic ESP32, S3 or C3).
* The Handy, firmware 4, in **Bluetooth mode** (not legacy mode). Close every other app that
  could grab it (Handy app, Intiface, …) — a Handy accepts only one Bluetooth connection.
* Lovense Remote on a phone.
* Nothing else from Lovense: the bridge ships with a working toy ID (see [The toy ID](#the-toy-id-important)).
* A PC with Arduino IDE 2.x (or arduino-cli) and Python 3 (for the helper tool).

## Quick start

### 1. Install the toolchain (once)

* Arduino IDE 2.x → Boards Manager → **esp32 by Espressif** (3.x).
* Library Manager → **NimBLE-Arduino by h2zero** (2.x).
* `python -m pip install pyserial esptool`

### 2. First flash (once, may need the BOOT button)

```
python tools/hlb.py flash --esptool
```

Many cheap boards have no working auto-reset. If esptool says *"Wrong boot mode"* or
*"No serial data"*: hold **BOOT**, tap **EN/RST**, release **BOOT**, then run

```
python tools/hlb.py flash --esptool --manual
```

> ⚠ If you flash from the Arduino IDE instead, pick a partition scheme **with OTA**
> (the default *"Default 4MB with spiffs"* is fine). *"Huge APP (No OTA)"* disables the
> button-free updates below. `!parts` in the console tells you which you have.

### 3. Every later update — no buttons

```
python tools/hlb.py flash
```

The tool talks to the running bridge over the normal serial console (`!ota …`), streams the new
firmware into the spare app slot, verifies the MD5 and reboots. ~30–70 s. If the bridge isn't
running it falls back to esptool.

### 4. Connect

1. Power the Handy in Bluetooth mode. The bridge finds and connects to it automatically
   (`[HANDY] READY` in the log; LED blinks fast).
2. In Lovense Remote → add toy → **HandyBridge** appears as a *Solace Pro*. Connect.
3. Use the Solace Pro position slider, patterns, or speed mode. Long-distance control works
   the same way, because the app relays everything to the toy over Bluetooth.

## The toy ID (important)

Right after connecting, Lovense Remote reads the toy's ID (`DeviceType;` → `BA:999:<ID>;`) and
**checks it with Lovense's servers**. An ID that doesn't belong to a real, registered Lovense toy
is rejected: the app shows *"Unknown Toy — please contact customer support"* and disconnects
~0.3 s later.

**Default:** the bridge reports `0082059AD3BD`, the public example ID from the
[lovesense-py protocol docs](https://github.com/qdot/lovesense-py/blob/master/docs/protocol.rst)
(`"C:11:0082059AD3BD;"`). Lovense's server accepted it in testing.

**Because every HandyBridge reports this same ID**, Lovense could start rejecting it at any time.
If you get "Unknown Toy", or if you own a Lovense toy anyway, report your own toy's ID instead:

```
python tools/hlb.py cmd "!set lvId A1B2C3D4E5F6" "!reboot"
```

(`A1B2C3D4E5F6` is a placeholder. The value is stored only in the ESP32's flash.)

How to find your toy's ID: it is the 12‑digit hex value after the second `:` in the toy's
`DeviceType` reply. With the real toy powered on (and the Lovense app closed), use a BLE tool
such as nRF Connect: connect, enable notifications on the `…0003…` characteristic, write
`DeviceType;` to the `…0002…` characteristic, and read the reply, e.g. `BA:<firmware>:A1B2C3D4E5F6;`.

## Using it

**Solace Pro position mode** (slider / patterns): the app streams `FSetSite:<0‑100>` about every
100 ms. The bridge buffers these, resamples them to an even 20 Hz and sends short overlapping
"go to X" moves, so the Handy glides instead of stuttering. It runs ~250 ms behind the app
(tunable).

**Speed mode / classic mode** (speed + stroke range): `Thrusting:<0‑20>` / `Mply:<speed>:<len>`
plus `SetStroke:<min>:<max>` become the Handy's own oscillation mode (HAMP) with the matching
speed and stroke zone.

**Hold behaviour:** the Lovense app itself sends position 1 (bottom) when it considers the slider
released (in its *hold* mode, a still finger counts as released after a couple of seconds).
That's the app, not the bridge — use the app's slider mode if you want the position to stay.

## Console & settings

Serial 115200 baud. `python tools/hlb.py monitor` to watch, `python tools/hlb.py cmd "<cmd>"`
to send. Every command:

| Command | |
|---|---|
| `!status` | one-line state |
| `!get` / `!set <key> <value>` / `!defaults` | settings (saved in flash) |
| `!lv <cmds>` | inject Lovense commands as if from the app, e.g. `!lv FSetSite:80;` |
| `!pos <0‑100>` · `!speed <0‑20> [len]` · `!stroke <lo> <hi>` | shortcuts for `!lv` |
| `!demo pos` / `!demo speed` / `!stop` | built-in test motion — no phone needed |
| `!lvlog` | last 200 app commands/replies with timestamps (protocol debugging) |
| `!seen` | BLE devices seen while scanning for the Handy |
| `!rescan` · `!handymode <n>` · `!parts` · `!reboot` · `!ping` · `!ota` | misc |

Settings (`!get` shows all with help):

| Key | Default | Meaning |
|---|---|---|
| `lvName` | `HandyBridge` | Bluetooth name (any name works — the app finds it by service UUID) |
| `lvType` | `BA` | Lovense type: `BA` = Solace Pro, `H` = Solace |
| `lvFw` | `999` | Reported firmware. High value = no "update firmware" nag |
| `lvId` | `0082059AD3BD` | Toy ID reported to the app (public example ID; set your own toy's if it's rejected; `-` = chip MAC) |
| `lvSvc` | `50300001-0023-…` | Lovense GATT service UUID |
| `handyAddr` | *(any)* | Only connect to this Handy address |
| `strokeMin` / `strokeMax` | 0 / 100 | Usable part of the Handy's travel, % |
| `invert` | 0 | Flip direction |
| `posMode` | 0 | 0 smoothed (recommended), 1 direct, 2 HSP (experimental, did not work on a Handy 1) |
| `smoothDelay` | 250 | Smoothed mode: ms behind live. Higher = smoother, more lag |
| `smoothLead` | 3 | Smoothed mode: aim N×50 ms ahead (overlapping moves) |
| `stopMode` | 1 | stop_on_target: 0 never, 1 always, 2 only when the stream holds |
| `minGap` | 50 | ms between position commands to the Handy (20 Hz) |
| `velMin` / `velMax` | 10 / 100 | Speed mode: Handy speed % at Lovense level 1 / 20 |
| `velScale` | 1 | HAMP velocity units (the Handy wants 0..1) |
| `hampAnchor` | 0 | Solace stroke-length anchor: 0 top, 1 center, 2 bottom |
| `idleStop` | 0 | Stop speed mode after N ms of app silence (0 = off) |
| `debug` | 1 | 0 quiet · 1 normal · 2 every packet |
| `led` | board LED | Status LED pin (−1 = none). Slow blink: looking for Handy · fast: waiting for app · solid: all linked |

### Tuning position mode

* Steppy on slow drags → `!set smoothLead 4` or `!set smoothDelay 350`.
* Too laggy → `!set smoothDelay 150` (below ~150 the app's update gaps start to show).
* Overshoots then snaps back → make sure `stopMode` is `1`.

## Latency — is an ESP32 the right tool?

Yes. The bridge adds ~10–30 ms of Bluetooth hop plus the deliberate smoothing buffer
(`smoothDelay`, 250 ms). The app only sends a position every ~90–120 ms, and remote control
through Lovense's servers adds far more than either. A phone can't easily act as a Lovense toy
for its own Lovense app, so a separate little BLE device is the simplest correct architecture.

## Troubleshooting

See [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md). Protocol details:
[docs/PROTOCOLS.md](docs/PROTOCOLS.md). Why the earlier attempt failed:
[docs/WHAT_WAS_WRONG.md](docs/WHAT_WAS_WRONG.md).

## Credits

* Handy FW4 `hdy_rpc` protobuf and FW3 `handyplug` protocol: from
  [buttplug.io](https://github.com/buttplugio/buttplug) (BSD‑3‑Clause) device configs and protocol
  implementations.
* Lovense handshake details (`unkown,` replies, server bind check):
  [openble](https://github.com/kadima-tech/openble) protocol notes,
  [buttplug.io docs](https://docs.buttplug.io/docs/stpihkal/protocols/lovense/).

Not affiliated with Lovense or The Handy / Ohdoki. Use your own devices.
