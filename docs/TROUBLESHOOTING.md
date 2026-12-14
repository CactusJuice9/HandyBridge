# Troubleshooting

Watch the log first: `python tools/hlb.py monitor`. `!status` gives a one-line summary.

## Handy side

| Symptom | Cause / fix |
|---|---|
| `[HANDY] scanning...` forever | Handy off, not in Bluetooth mode, or another app is connected to it. `!seen` lists what the bridge can see. |
| `no known Handy service` + a service list starting `1775244d` | The Handy is in **legacy** Bluetooth mode (FW3 protocol). Switch it back to normal Bluetooth mode, or let the bridge use its FW3 fallback (untested). |
| `request #N rejected: code 262 Not supported` for battery | Normal on a Handy 1 (no battery). |
| Speed mode always full speed | `velScale` must be `1`. The log warns if the Handy reports a clamped velocity. |
| Position overshoots then snaps back | `!set stopMode 1` |
| Position steppy / jerky | `!set smoothLead 4`, or raise `smoothDelay`. Make sure `posMode` is `0`. |
| Position does nothing after trying `posMode 2` | HSP left the Handy in HSP mode; `!set posMode 0` and move the slider again (the bridge switches the mode back). |
| Direction reversed | `!set invert 1` |
| Uses too much / too little of the travel | `strokeMin` / `strokeMax` |

## Lovense app side

| Symptom | Cause / fix |
|---|---|
| Bridge not listed | Is it advertising? (`!status` → `app=advertising`). Phone Bluetooth + location permission on. Reboot the bridge. |
| "Unknown Toy — please contact customer support" | Toy ID rejected by Lovense's server (made-up ID, or the shared default ID got blocked). `!set lvId <your own toy's ID>` then `!reboot`. See README → *The toy ID*. |
| Connects then drops immediately | Same as above, or a handshake reply problem — check `!lvlog` for the last commands before `app disconnected`. |
| "Update firmware" prompt | `!set lvFw 999`, reconnect. **Never** run the app's firmware update on the bridge. |
| Position drops to the bottom while holding the slider still | App behaviour in its *hold* mode (it sends position 1 when it thinks you let go). Use slider mode. |

## Flashing

| Symptom | Fix |
|---|---|
| `Wrong boot mode detected (0x13)` / `No serial data received` | Board has no auto-reset: hold BOOT, tap EN, release BOOT, then `hlb.py flash --esptool --manual`. Only needed for the first install. |
| `OTA ERR begin: Partition Could Not be Found` | Firmware was flashed with a no-OTA partition scheme. Re-flash once with `hlb.py flash --esptool`. |
| `OTA ERR timeout at 0` | USB hiccup; the tool retries automatically (3×, falls back to 115200 baud). |
| Garbled / repeated text in a serial monitor on Windows | Some USB-serial drivers duplicate data with blocking timed reads. `hlb.py` uses polling reads and syncs with `!ping` first. |
