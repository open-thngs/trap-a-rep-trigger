#!/usr/bin/env python3
"""reptrap - control a RepTrap device over USB.

Talks to the device's serial console (USB-Serial-JTAG). The device is found
automatically; with several devices connected choose one with --port or --device.

Examples:
  reptrap status
  reptrap mode count
  reptrap time sync
  reptrap events export            (only new events since the last export)
  reptrap factory-cal
  reptrap walktest 120
  reptrap shell
"""
import argparse
import csv
import os
import re
import statistics
import sys
import threading
import time
from datetime import datetime, timezone

try:
    import serial  # type: ignore[import-untyped]
    from serial.tools import list_ports  # type: ignore[import-untyped]
except ImportError:
    sys.exit("pyserial is missing. Install it with:  pip install pyserial")

ESPRESSIF_VID = 0x303A
USB_JTAG_PID = 0x1001
PROMPT = "reptrap>"
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
ESP_LOG = re.compile(r"^[IWE] \(\d+\) \w+:")  # firmware log lines, e.g. "I (1949) tof: ..."
MODES = ["photo", "count", "both"]
PROFILES = ["eco", "balanced", "fast", "custom", "max"]
TOF_ROW = re.compile(r"^\s+([1-4])\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+\((\d+)\)", re.M)
CSV_HEADER = "device,nr,animal,first,start_utc,device_s,sensor,duration_ms,min_dist_mm,height_mm,stale"
CSV_ROW = re.compile(r"^[0-9a-f:]{17},\d+,\d+,[01],[0-9T:.\-Z]*,\d+\.\d\d,[1-4],\d+,\d+,\d+,[01]$")
OLD_HEADER = "nr,animal,start_utc,device_s,sensor,duration_ms,min_dist_mm,height_mm,stale"  # firmware before 2026-12
OLD_ROW = re.compile(r"^\d+,\d+,[0-9T:.\-Z]*,\d+\.\d\d,[1-4],\d+,\d+,\d+,[01]$")


class DeviceError(Exception):
    pass


# ---------------------------------------------------------------- connection


def find_ports():
    return [p for p in list_ports.comports() if p.vid == ESPRESSIF_VID and p.pid == USB_JTAG_PID]


def pick_port(args):
    if args.port:
        return args.port
    ports = find_ports()
    if args.device:
        want = args.device.upper().replace("-", ":")
        ports = [p for p in ports if (p.serial_number or "").upper() == want]
    if not ports:
        raise DeviceError("no RepTrap found on USB (battery in, switched on, cable connected?)")
    if len(ports) > 1:
        lst = "\n".join(f"  {p.device}  {p.serial_number}" for p in ports)
        raise DeviceError("several devices connected, choose one with --port or --device:\n" + lst)
    return ports[0].device


class Device:
    def __init__(self, port):
        s = serial.Serial()
        s.port = port
        s.baudrate = 115200
        s.timeout = 0.05
        s.dtr = False  # DTR/RTS would reset the ESP32-S3
        s.rts = False
        try:
            s.open()
        except serial.SerialException as e:
            raise DeviceError(f"cannot open {port}: {e}\n(is another terminal / monitor still open?)")
        self.s = s
        self.port = port

    def close(self):
        self.s.close()

    def read(self):
        d = self.s.read(self.s.in_waiting or 1)
        return ANSI.sub("", d.decode("utf-8", "replace")).replace("\r", "") if d else ""

    def drain(self, quiet=0.15):
        end = time.time() + quiet
        while time.time() < end:
            if self.read():
                end = time.time() + quiet

    def cmd(self, line, timeout=15.0, on_line=None, check=True, logs=False):
        """Runs one console command and returns its output (without echo and prompt).

        timeout: maximum silence before giving up; on_line: called for every output line as it arrives;
        logs: keep firmware log lines (I/W/E (ms) tag: ...)."""
        self.drain()
        self.s.write((line + "\r").encode())
        buf = ""
        start = -1
        pos = scan = 0
        deadline = time.time() + timeout
        while True:
            d = self.read()
            now = time.time()
            if d:
                buf += d
                deadline = max(deadline, now + 5.0)
            if start < 0:
                i = buf.find(line)
                j = buf.find("\n", i) if i >= 0 else -1
                if j >= 0:
                    start = pos = scan = j + 1
            if start >= 0 and d:
                p = buf.find(PROMPT, max(start, scan - len(PROMPT)))
                scan = len(buf)
                end = p if p >= 0 else buf.rfind("\n", pos) + 1
                if on_line and end > pos:
                    for ln in buf[pos:end].splitlines():
                        if logs or not ESP_LOG.match(ln):
                            on_line(ln)
                    pos = end
                if p >= 0:
                    out = buf[start:p]
                    break
            if now > deadline:
                raise DeviceError(f"no answer to '{line}' (device busy or not a RepTrap?)")
        lines = [l for l in out.splitlines()
                 if not l.startswith("Command returned non-zero") and (logs or not ESP_LOG.match(l))]
        out = "\n".join(lines).strip("\n")
        failed = "Command returned non-zero" in buf[start:] or out.startswith("Unrecognized command")
        if check and failed:
            raise DeviceError(out or f"'{line}' failed")
        return out


# ---------------------------------------------------------------- helpers


def ask(text):
    """Waits for Enter. Returns False when the user types s (skip); q aborts."""
    try:
        r = input(f"\n{text}\n  [Enter = go, s = skip, q = quit] ").strip().lower()
    except EOFError:
        r = "q"
    if r == "q":
        raise KeyboardInterrupt
    return r != "s"


def confirm(text, yes):
    if yes:
        return True
    try:
        return input(f"{text} [y/N] ").strip().lower() in ("y", "yes", "j", "ja")
    except EOFError:
        return False


def measure(dev, n, sensor=0):
    """Runs 'tof n' and returns {sensor: [(dist, status, sigma, signal, threshold), ...]}."""
    out = dev.cmd(f"tof {n} {sensor}", timeout=10 + n * 0.5)
    res = {k: [] for k in range(1, 5)}
    for m in TOF_ROW.finditer(out):
        k, dist, status, sigma, signal, _amb, _spad, thr = map(int, m.groups())
        res[k].append((dist, status, sigma, signal, thr))
    return res


def print_stats(res, target=None):
    head = "sensor  valid   mean    sd   min   p5   max  signal  threshold"
    if target:
        head += f"  error vs {target} mm"
    print(head)
    worst = 0.0
    for k, rows in res.items():
        if not rows:
            continue
        v = sorted(r[0] for r in rows if r[1] == 0)
        if not v:
            print(f"  {k}     {0:2d}/{len(rows):2d}   (no valid measurement)")
            continue
        sig = statistics.mean(r[3] for r in rows if r[1] == 0)
        mean = statistics.mean(v)
        line = (f"  {k}     {len(v):2d}/{len(rows):2d}  {mean:6.1f}  {statistics.pstdev(v):4.1f}  {v[0]:4d}"
                f"  {v[len(v) // 20]:4d}  {v[-1]:4d}  {sig:6.0f}  {rows[0][4]:6d}")
        if target:
            err = mean - target
            worst = max(worst, abs(err))
            line += f"  {err:+6.1f}"
        print(line)
    return worst


def parse_unix(text):
    m = re.search(r"\((\d+)\)", text)
    return int(m.group(1)) if m else None


def fmt_utc(t):
    return datetime.fromtimestamp(t, timezone.utc).strftime("%Y-%m-%d %H:%M:%S UTC")


def time_sync(dev):
    """Sets the device clock to the PC clock, aligned to a full second."""
    time.sleep(1.0 - (time.time() % 1.0))
    now = int(round(time.time()))
    out = dev.cmd(f"time set {now}")
    return now, out


# ---------------------------------------------------------------- commands


def c_list(_dev, _a):
    ports = find_ports()
    if not ports:
        print("no RepTrap found on USB")
    for p in ports:
        print(f"{p.device}  {p.serial_number}")


def c_status(dev, _a):
    print(dev.cmd("status"))


def c_raw(dev, a):
    print(dev.cmd(" ".join(a.line), timeout=a.timeout, check=False, logs=True))


def c_mode(dev, a):
    if a.mode:
        dev.cmd(f"config set mode {MODES.index(a.mode)}", timeout=90)
    st = dev.cmd("status")
    print("\n".join(l for l in st.splitlines() if l.startswith(("mode", "state", "profile"))))


def c_config(dev, a):
    if a.action in (None, "get"):
        print(dev.cmd("config get" + (f" {a.args[0]}" if a.args else "")))
    elif a.action == "set":
        if not a.args or len(a.args) % 2:
            raise DeviceError("usage: reptrap config set <name> <value> [<name> <value> ...]")
        for name, value in zip(a.args[::2], a.args[1::2]):
            if name == "mode" and value in MODES:
                value = str(MODES.index(value))
            if name == "profile" and value in PROFILES:
                value = str(PROFILES.index(value))
            out = dev.cmd(f"config set {name} {value}", timeout=90)
            if out:
                print(out)
            print(dev.cmd(f"config get {name}"))
    elif a.action == "reset":
        if confirm("Reset all settings to the defaults (factory calibration is kept)?", a.yes):
            dev.cmd("config reset", timeout=90)
            print("settings reset")


def c_calibrate(dev, a):
    if a.countdown:
        print("Countdown: keep the area under the device clear ...")
    dev.cmd("calibrate" + (" -c" if a.countdown else ""), timeout=180)
    st = dev.cmd("status")
    print("\n".join(l for l in st.splitlines() if l.startswith("  ")))


def c_tof(dev, a):
    res = measure(dev, a.n, a.sensor)
    if a.raw:
        print("sensor  dist  status  sigma  signal")
        for k, rows in res.items():
            for r in rows:
                print(f"  {k}     {r[0]:4d}   {r[1]:3d}    {r[2]:4d}   {r[3]:5d}")
    print_stats(res, a.target)


def c_walktest(dev, a):
    secs = a.seconds
    dev.cmd(f"walktest {secs}")
    print(f"Walk test for {secs} s: LED 1 red, 2 green, 3 blue, 4 yellow, several white. Ctrl+C ends it.")
    end = time.time() + secs + 1
    pending = ""
    try:
        while time.time() < end:
            pending += dev.read()
            while "\n" in pending:
                ln, pending = pending.split("\n", 1)
                if ln.startswith("walktest"):
                    print(f"{datetime.now():%H:%M:%S.%f}"[:-3] + "  " + ln[len("walktest "):])
    except KeyboardInterrupt:
        pass
    finally:
        dev.cmd("walktest stop", check=False)
        print("walk test stopped")


def c_time(dev, a):
    if a.action == "sync":
        now, out = time_sync(dev)
        print(f"device clock set to {fmt_utc(now)}")
        return
    t0 = time.time()
    dev_t = parse_unix(dev.cmd("time"))
    if dev_t is None or dev_t < 1600000000:
        print("device clock is not set -> reptrap time sync")
        return
    diff = dev_t - t0
    print(f"device: {fmt_utc(dev_t)}\nPC:     {fmt_utc(int(t0))}\ndifference: {round(diff):+d} s (device minus PC)")


def c_events(dev, a):
    if a.action is None:
        print(dev.cmd("events", timeout=30))
    elif a.action == "clear":
        print(dev.cmd("events", timeout=30).splitlines()[0])
        if confirm("Erase ALL stored counting events on the device?", a.yes):
            dev.cmd("events clear", timeout=120)
            print("event store erased")
    elif a.action == "export":
        export_events(dev, a)


def events_info(dev):
    """Parses 'events info'; None with firmware that has no incremental export."""
    m = re.search(r"events info: (.*)", dev.cmd("events info", timeout=60))
    if not m:
        return None
    kv = dict(x.split("=", 1) for x in m.group(1).split())
    return {k: (v if k == "device" else int(v)) for k, v in kv.items()}


def unique_name(name):
    if not os.path.exists(name):
        return name
    base, ext = os.path.splitext(name)
    k = 2
    while os.path.exists(f"{base}_{k}{ext}"):
        k += 1
    return f"{base}_{k}{ext}"


def export_events(dev, a):
    info = events_info(dev)
    if info is None:
        print("note: the device firmware has no incremental export yet, exporting everything")
    elif not a.all:
        if info["lost"]:
            print(f"WARNING: {info['lost']} records since the last export were overwritten before they were exported "
                  "(the event store was full). Export more often.")
        if info["new_events"] == 0:
            print(f"no new events since the last export (up to record {info['mark']}). "
                  "Use --all to export everything stored.")
            return
    if not a.no_sync:
        now, _ = time_sync(dev)
        print(f"device clock synced ({fmt_utc(now)}), drift is corrected in the export")
    only_new = info is not None and not a.all
    out = dev.cmd("events csv new" if only_new else "events csv", timeout=60)
    if info is None:
        header, rows = OLD_HEADER, [l for l in out.splitlines() if OLD_ROW.match(l)]
    else:
        header, rows = CSV_HEADER, [l for l in out.splitlines() if CSV_ROW.match(l)]
    # lines that look like event rows but do not match the expected format: the firmware and
    # this tool do not fit together. Better stop than write an empty file.
    looks = [l for l in out.splitlines() if l.count(",") >= 8 and l != header and not l.startswith(("nr,", "device,"))]
    if len(looks) != len(rows):
        sys.exit(f"error: the device sent {len(looks)} event lines, {len(rows)} in the expected format. "
                 "The firmware and reptrap do not match, update both. Nothing was written.")
    parsed = list(csv.DictReader([header] + rows))
    if a.file:
        # never overwrite: with incremental exports the old file may hold data that is not on the device any more
        name = unique_name(a.file)
        if name != a.file:
            print(f"note: {a.file} exists already, writing {name} instead")
    else:
        dev_id = (info or {}).get("device", "device").replace(":", "")
        name = unique_name(f"reptrap_{dev_id}_{datetime.now():%Y-%m-%d_%H%M}{'_all' if a.all else ''}.csv")
    with open(name, "w", newline="", encoding="utf-8") as f:
        f.write(header + "\n")
        for r in rows:
            f.write(r + "\n")
    if info is not None and parsed:
        last = max(int(r["nr"]) for r in parsed)
        if last > info["mark"]:
            dev.cmd(f"events mark {last}")  # only after the file is written
    times = sorted(r["start_utc"] for r in parsed if r["start_utc"])
    if info is None:
        animals = len({r["animal"] for r in parsed if r["animal"] != "0"})
        cont = 0
    else:
        # animal 0: its first event was overwritten, each such event counts on its own
        animals = sum(1 for r in parsed if r["first"] == "1" or r["animal"] == "0")
        firsts = {r["animal"] for r in parsed if r["first"] == "1"}
        cont = len({r["animal"] for r in parsed if r["animal"] not in firsts and r["animal"] != "0"})
    span = f", {times[0][:19].replace('T', ' ')} to {times[-1][:19].replace('T', ' ')} UTC" if times else ""
    print(f"{len(parsed)} sensor events, {animals} animals{span} -> {name}")
    if cont:
        print(f"  {cont} animal(s) started before this export (counted in the previous file)")
    untimed = sum(1 for r in parsed if not r["start_utc"])
    if untimed:
        print(f"warning: {untimed} events have no time (the clock was not set during that period)")


def c_log(dev, a):
    if a.action == "clear":
        if confirm("Clear the trigger log?", a.yes):
            dev.cmd("log clear")
        return
    print(dev.cmd(f"log show {a.n}", timeout=30))


def c_factory_cal(dev, a):
    if a.show:
        print(dev.cmd("factory_cal show"))
        return
    if a.clear:
        if confirm("Delete the stored offset/crosstalk calibration?", a.yes):
            print(dev.cmd("factory_cal clear", timeout=120))
        return
    show = lambda ln: print("  " + ln) if ln.startswith("sensor") else None
    print("Factory calibration of offset and cover glass crosstalk. Needed once per device;\n"
          "the values are stored on the device and survive config reset and firmware updates.\n"
          "Use a flat, white or light grey surface (wall, cardboard) covering all four sensors.\n"
          "Measure distances from the cover glass (or the sensors without glass).")
    if ask(f"Step 1/3 offset: surface {a.near} mm in front of the device."):
        dev.cmd(f"factory_cal {a.near}", timeout=180, on_line=show)
        print_stats(measure(dev, 30), a.near)
    if a.no_glass:
        print("\nNo cover glass: crosstalk step skipped.")
    else:
        if ask(f"Step 2/3 crosstalk: surface {a.far} mm in front of the device."):
            dev.cmd(f"factory_cal xtalk {a.far}", timeout=180, on_line=show)
            worst = print_stats(measure(dev, 40), a.far)
            print("  OK" if worst <= 10 else f"  warning: up to {worst:.0f} mm off - repeat with a flatter target?")
        if ask("Step 3/3 check: point the device at open space (ceiling > 1.5 m away or sky), nothing in front."):
            res = measure(dev, 60)
            print_stats(res)
            close = sum(1 for rows in res.values() for r in rows if r[1] == 0 and r[0] < 150)
            if close:
                print(f"  warning: {close} valid measurements closer than 150 mm: crosstalk from the glass is not\n"
                      "  fully compensated (or something was in front). Check the glass and repeat step 2.")
            else:
                print("  OK: no phantom targets from the cover glass")
    print("\nDone. Place the device at its spot, then: reptrap calibrate")


def c_simple(command, timeout=30):
    def run(dev, _a):
        out = dev.cmd(command, timeout=timeout)
        if out:
            print(out)
    return run


def c_reboot(dev, _a):
    dev.drain()
    dev.s.write(b"reboot\r")
    time.sleep(0.5)
    print("device restarts: setup with countdown, then calibration")


def c_shell(dev, _a):
    print(f"Console of the device on {dev.port}. Type 'help' for device commands, Ctrl+C or 'exit' to leave.")
    stop = threading.Event()

    def reader():
        while not stop.is_set():
            d = dev.read()
            if d:
                sys.stdout.write(d)
                sys.stdout.flush()

    t = threading.Thread(target=reader, daemon=True)
    t.start()
    dev.s.write(b"\r")
    try:
        while True:
            line = input()
            if line.strip() in ("exit", "quit"):
                break
            dev.s.write((line + "\r").encode())
    except (KeyboardInterrupt, EOFError):
        pass
    finally:
        stop.set()
        t.join(0.5)
        print()


# ---------------------------------------------------------------- main


def build_parser():
    p = argparse.ArgumentParser(prog="reptrap", description="Control a RepTrap device over USB.",
                                formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__.split("\n\n", 2)[2])
    p.add_argument("--port", help="serial port, e.g. COM5 (default: find automatically)")
    p.add_argument("--device", help="choose by MAC address, e.g. dc:54:75:f1:df:44")
    sub = p.add_subparsers(dest="command", metavar="<command>")

    def add(name, func, help_, **kw):
        sp = sub.add_parser(name, help=help_, **kw)
        sp.set_defaults(func=func)
        return sp

    add("list", c_list, "list connected devices").set_defaults(no_device=True)
    add("status", c_status, "mode, sensors, baselines, counters")
    sp = add("mode", c_mode, "show or set the operating mode")
    sp.add_argument("mode", nargs="?", choices=MODES)
    sp = add("config", c_config, "show / change settings")
    sp.add_argument("action", nargs="?", choices=["get", "set", "reset"])
    sp.add_argument("args", nargs="*")
    sp.add_argument("-y", "--yes", action="store_true")
    sp = add("calibrate", c_calibrate, "measure a new background for all sensors")
    sp.add_argument("-c", "--countdown", action="store_true", help="with hands-off countdown")
    sp = add("walktest", c_walktest, "live view of detections (LED + printed)")
    sp.add_argument("seconds", nargs="?", type=int, default=300)
    sp = add("tof", c_tof, "measure and show per-sensor statistics")
    sp.add_argument("n", nargs="?", type=int, default=40, help="samples per sensor")
    sp.add_argument("--sensor", type=int, default=0, choices=range(0, 5))
    sp.add_argument("--target", type=int, help="known distance in mm, shows the error")
    sp.add_argument("--raw", action="store_true", help="print every measurement")
    sp = add("time", c_time, "show the device clock, or sync it with the PC")
    sp.add_argument("action", nargs="?", choices=["sync"])
    sp = add("events", c_events, "counting mode: summary, export to CSV, clear")
    sp.add_argument("action", nargs="?", choices=["export", "clear"])
    sp.add_argument("file", nargs="?", help="export: file name (default: reptrap_<device>_<date>_<time>.csv)")
    sp.add_argument("--all", action="store_true", help="export everything stored, not only what is new")
    sp.add_argument("--no-sync", action="store_true", help="export without setting the clock first")
    sp.add_argument("-y", "--yes", action="store_true")
    sp = add("log", c_log, "trigger log (photo mode)")
    sp.add_argument("action", nargs="?", choices=["show", "clear"])
    sp.add_argument("n", nargs="?", type=int, default=50)
    sp.add_argument("-y", "--yes", action="store_true")
    sp = add("factory-cal", c_factory_cal, "guided offset + cover glass crosstalk calibration")
    sp.add_argument("--near", type=int, default=100, help="offset distance in mm (default 100)")
    sp.add_argument("--far", type=int, default=300, help="crosstalk distance in mm (default 300)")
    sp.add_argument("--no-glass", action="store_true", help="device without cover glass: offset only")
    sp.add_argument("--show", action="store_true", help="only show the stored values")
    sp.add_argument("--clear", action="store_true", help="delete the stored values")
    sp.add_argument("-y", "--yes", action="store_true")
    add("trigger", c_simple("trigger"), "take a photo")
    add("i2c", c_simple("i2c_scan"), "list I2C devices (expect 0x14 0x1e 0x28 0x32)")
    sp = add("led", lambda d, a: print(d.cmd(f"led {a.color} {a.ms}", timeout=a.ms / 1000 + 5)), "test the LED")
    sp.add_argument("color", choices=["off", "red", "green", "blue", "yellow", "cyan", "magenta", "white"])
    sp.add_argument("ms", nargs="?", type=int, default=1000)
    add("reboot", c_reboot, "restart the device (full setup with countdown)")
    add("shell", c_shell, "interactive device console")
    sp = add("raw", c_raw, "send any console command, e.g. reptrap raw help")
    sp.add_argument("line", nargs="+")
    sp.add_argument("--timeout", type=float, default=30)
    return p


def main(argv=None):
    p = build_parser()
    a, extra = p.parse_known_args(argv)
    # argparse leaves an optional positional after a flag unparsed ("events export --all f.csv")
    if extra and a.command == "events" and getattr(a, "file", None) is None and len(extra) == 1 and not extra[0].startswith("-"):
        a.file, extra = extra[0], []
    if extra:
        p.error("unrecognized arguments: " + " ".join(extra))
    if not a.command:
        p.print_help()
        return 1
    try:
        if getattr(a, "no_device", False):
            a.func(None, a)
            return 0
        dev = Device(pick_port(a))
        try:
            a.func(dev, a)
        finally:
            dev.close()
    except DeviceError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\naborted", file=sys.stderr)
        return 130
    return 0


if __name__ == "__main__":
    sys.exit(main())
