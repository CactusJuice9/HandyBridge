#!/usr/bin/env python3
"""
hlb.py - build / flash / monitor tool for the Handy-Lovense Bridge.

  python tools/hlb.py build                 compile firmware (arduino-cli)
  python tools/hlb.py flash                 build + flash (serial update if the bridge is running,
                                            otherwise esptool - hold BOOT on boards without auto-reset)
  python tools/hlb.py flash --esptool       force a full esptool flash (first install / recovery)
  python tools/hlb.py monitor [-t SECONDS]  print serial output (also appended to logs/serial.log)
  python tools/hlb.py cmd "!status" [-t 2]  send console command(s) and print the reply
  python tools/hlb.py ports                 list serial ports

Requires: Python 3.8+, pyserial, esptool  (pip install pyserial esptool)
Opening the port never resets the board (DTR/RTS are held low).
"""
import argparse, hashlib, os, shutil, subprocess, sys, time, glob

try:
    import serial
    import serial.tools.list_ports
except ImportError:
    sys.exit("pyserial missing: python -m pip install pyserial esptool")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKETCH = os.path.join(ROOT, "firmware", "HandyLovenseBridge")
BUILD = os.path.join(ROOT, "build")
LOGS = os.path.join(ROOT, "logs")
DEFAULT_FQBN = "esp32:esp32:esp32"
KNOWN_VIDS = {0x10C4, 0x1A86, 0x303A, 0x0403}   # CP210x, CH340, Espressif native USB, FTDI


def find_cli():
    for c in [shutil.which("arduino-cli"),
              r"C:\Program Files\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe",
              os.path.expandvars(r"%LOCALAPPDATA%\Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"),
              "/Applications/Arduino IDE.app/Contents/Resources/app/lib/backend/resources/arduino-cli"]:
        if c and os.path.exists(c):
            return c
    sys.exit("arduino-cli not found. Install the Arduino IDE 2.x or arduino-cli.")


def find_port(port):
    if port:
        return port
    cands = [p for p in serial.tools.list_ports.comports() if p.vid in KNOWN_VIDS]
    if not cands:
        sys.exit("No ESP32 serial port found. Plug the board in or pass --port.")
    return cands[0].device


def open_port(port, baud=115200):
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = port, baud, 0   # non-blocking; see rd()
    s.dtr = False      # do NOT reset the board on open
    s.rts = False
    s.open()
    # Windows replays stale/garbled bytes buffered while no program had the port open: drop them
    # Keep discarding until the line has been quiet for 150 ms (max 1.5 s).
    end, quiet_since = time.time() + 1.5, time.time()
    while time.time() < end and time.time() - quiet_since < 0.15:
        if rd(s):
            quiet_since = time.time()
    s.reset_input_buffer()
    return s


def rd(s):
    """Poll-style read. Blocking reads with a timeout return duplicated chunks on some
    Windows USB-serial drivers (seen with CP210x), so only read what is already waiting."""
    n = s.in_waiting
    if n:
        return s.read(n)
    time.sleep(0.01)
    return b""


def log_write(text):
    os.makedirs(LOGS, exist_ok=True)
    with open(os.path.join(LOGS, "serial.log"), "a", encoding="utf-8") as f:
        f.write(text)


# ------------------------------------------------------------------ build
def build(fqbn):
    cli = find_cli()
    os.makedirs(BUILD, exist_ok=True)
    print(f"[build] {fqbn}")
    r = subprocess.run([cli, "compile", "--fqbn", fqbn, "--output-dir", BUILD, SKETCH],
                       capture_output=True, text=True)
    out = r.stdout + r.stderr
    for line in out.splitlines():
        if "error" in line.lower() or "Sketch uses" in line or "Global variables" in line:
            print("   " + line)
    if r.returncode != 0:
        print(out[-4000:])
        sys.exit("[build] FAILED")
    app = os.path.join(BUILD, "HandyLovenseBridge.ino.bin")
    merged = os.path.join(BUILD, "HandyLovenseBridge.ino.merged.bin")
    return app, merged if os.path.exists(merged) else None


# ------------------------------------------------------------------ serial helpers
def read_for(s, seconds, echo=True, until=None):
    buf, end = b"", time.time() + seconds
    while time.time() < end:
        d = rd(s)
        if d:
            buf += d
            txt = d.decode("utf-8", "replace")
            log_write(txt)
            if echo:
                sys.stdout.write(txt); sys.stdout.flush()
            if until and until.encode() in buf:
                break
    return buf.decode("utf-8", "replace")


def ping(port):
    try:
        s = open_port(port)
    except serial.SerialException as e:
        sys.exit(f"Cannot open {port}: {e}")
    try:
        s.reset_input_buffer()
        for _ in range(3):
            s.write(b"\n!ping\n")
            out = read_for(s, 1.0, echo=False, until="PONG HLB")
            if "PONG HLB" in out:
                return True
        return False
    finally:
        s.close()


# ------------------------------------------------------------------ serial OTA
def wait_line(s, prefix, timeout):
    buf, end = "", time.time() + timeout
    while time.time() < end:
        d = rd(s)
        if not d:
            continue
        buf += d.decode("utf-8", "replace")
        while "\n" in buf:
            line, buf = buf.split("\n", 1)
            line = line.strip()
            if line.startswith("OTA "):
                return line
    return None


def serial_ota(port, app_bin, baud):
    data = open(app_bin, "rb").read()
    md5 = hashlib.md5(data).hexdigest()
    print(f"[ota] {len(data)} bytes md5 {md5} via {port}" + (f" @ {baud} baud" if baud else ""))
    s = open_port(port)
    try:
        s.reset_input_buffer()
        s.write(f"\n!ota {len(data)} {md5} {baud or 0}\n".encode())
        line = wait_line(s, "OTA", 10)
        if not line or not line.startswith("OTA READY"):
            sys.exit(f"[ota] device did not accept the update: {line}")
        chunk = int(line.split()[2])
        if baud:
            time.sleep(0.15)
            s.baudrate = baud
            s.reset_input_buffer()
        sent, t0 = 0, time.time()
        while sent < len(data):
            part = data[sent:sent + chunk]
            s.write(part)
            line = wait_line(s, "OTA", 10)
            if not line or not line.startswith("OTA ACK"):
                sys.exit(f"[ota] failed at {sent}: {line}")
            sent += len(part)
            pct = sent * 100 // len(data)
            sys.stdout.write(f"\r[ota] {pct:3d}%  {sent}/{len(data)}"); sys.stdout.flush()
        print()
        line = wait_line(s, "OTA", 30)
        if not line or not line.startswith("OTA OK"):
            sys.exit(f"[ota] verify failed: {line}")
        print(f"[ota] done in {time.time() - t0:.1f}s - device rebooting")
    finally:
        s.close()


# ------------------------------------------------------------------ esptool
def esptool_flash(port, merged, app_bin, manual=False):
    # manual=True: the board was already put in download mode by hand
    # (hold BOOT, tap EN/RST, release BOOT), so esptool must not reset it.
    cmd = [sys.executable, "-m", "esptool", "--port", port, "--baud", "460800",
           "--before", "no-reset" if manual else "default-reset", "--after", "hard-reset", "write-flash", "-z"]
    cmd += ["0x0", merged] if merged else ["0x10000", app_bin]
    print("[esptool] If this board has no auto-reset: HOLD the BOOT button now and keep holding")
    print("          until 'Writing at ...' appears (tap EN/RST once while holding if it waits).")
    r = subprocess.run(cmd)
    if r.returncode != 0:
        sys.exit("[esptool] FAILED")


# ------------------------------------------------------------------ commands
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port")
    ap.add_argument("--fqbn", default=os.environ.get("HLB_FQBN", DEFAULT_FQBN))
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("ports")
    sub.add_parser("build")
    f = sub.add_parser("flash")
    f.add_argument("--esptool", action="store_true", help="force esptool (first flash / recovery)")
    f.add_argument("--no-build", action="store_true")
    f.add_argument("--manual", action="store_true", help="board already in download mode (BOOT held + EN tapped)")
    f.add_argument("--baud", type=int, default=921600, help="serial-update speed (0 = keep 115200)")
    m = sub.add_parser("monitor")
    m.add_argument("-t", "--time", type=float, default=0, help="seconds (0 = until Ctrl+C)")
    c = sub.add_parser("cmd")
    c.add_argument("lines", nargs="+")
    c.add_argument("-t", "--time", type=float, default=1.5)
    a = ap.parse_args()

    if a.cmd == "ports":
        for p in serial.tools.list_ports.comports():
            print(p.device, "|", p.description, "|", p.hwid)
        return
    if a.cmd == "build":
        build(a.fqbn)
        return

    port = find_port(a.port)
    if a.cmd == "flash":
        app, merged = (os.path.join(BUILD, "HandyLovenseBridge.ino.bin"),
                       os.path.join(BUILD, "HandyLovenseBridge.ino.merged.bin")) if a.no_build else build(a.fqbn)
        if merged and not os.path.exists(merged):
            merged = None
        if not a.esptool and not a.manual and ping(port):
            # up to 3 attempts; after a failed fast attempt fall back to 115200 baud
            baud = a.baud
            for attempt in range(3):
                try:
                    serial_ota(port, app, baud)
                    break
                except SystemExit as e:
                    if attempt == 2:
                        raise
                    print(f"{e}\n[ota] retrying ({attempt + 2}/3)")
                    baud = 0
                    time.sleep(3)
        else:
            if not a.esptool:
                print("[flash] bridge firmware not answering - using esptool")
            esptool_flash(port, merged, app, a.manual)
        s = open_port(port)
        read_for(s, 6)
        s.close()
    elif a.cmd == "monitor":
        s = open_port(port)
        print(f"[monitor] {port} (Ctrl+C to quit)")
        try:
            read_for(s, a.time if a.time > 0 else 10 ** 9)
        except KeyboardInterrupt:
            pass
        s.close()
    elif a.cmd == "cmd":
        s = open_port(port)
        # Sync: discard everything until the bridge answers a ping, so stale or replayed
        # bytes from the USB-serial driver never mix into the command's output.
        s.write(b"\n!ping\n")
        read_for(s, 2.0, echo=False, until="PONG HLB")
        time.sleep(0.05)
        rd(s)
        for line in a.lines:
            s.write((line + "\n").encode())
            time.sleep(0.15)
        read_for(s, a.time)
        s.close()


if __name__ == "__main__":
    main()
