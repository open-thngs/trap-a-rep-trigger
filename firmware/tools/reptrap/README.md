# reptrap – PC command line tool

Controls a RepTrap over USB. It finds the device on its own, wraps the [console commands](../../docs/console.md)
and adds a guided factory calibration and an incremental event export.

## Installation

Requires Python 3.8+ and pyserial.

```sh
pip install -e firmware/tools/reptrap        # installs the "reptrap" command and pyserial
```

You can also run it without installing:

```sh
pip install pyserial
python firmware/tools/reptrap/reptrap.py <command>
```

With `-e` the command always runs the file in the repository, so it stays in step with the firmware.
A copy installed without `-e` must be installed again after every update.

## Usage

```
reptrap [--port COM5 | --device dc:54:75:f1:df:44] <command>
```

The device must have a battery inserted and be switched on. With several devices connected, choose
one with `--port` or `--device` (MAC address). Close other serial monitors first: only one program can
use the port.

| Command | Purpose |
|---|---|
| `list` | connected devices (port and MAC) |
| `status` | mode, sensors, baselines, counters |
| `mode [photo\|count\|both]` | show or set the operating mode |
| `config [get [name]]` | show settings |
| `config set <name> <value> ...` | change settings. `mode` and `profile` also accept names (`count`, `fast`, …). |
| `config reset [-y]` | restore the defaults |
| `calibrate [-c]` | new background (`-c`: with countdown) |
| `walktest [seconds]` | prints every detection (default 300 s; Ctrl+C ends it) |
| `tof [n] [--sensor k] [--target mm] [--raw]` | per-sensor statistics: mean, sd, p5, signal (default 40 samples). `--target` shows the error against a known distance. |
| `factory-cal [--near 100] [--far 300] [--no-glass]` | guided offset and cover-glass crosstalk calibration, with checks |
| `factory-cal --show \| --clear` | stored calibration values |
| `time [sync]` | device clock vs. PC, or set it from the PC |
| `events` | counting summary |
| `events export [file.csv] [--all] [--no-sync]` | export events to CSV, see below |
| `events clear [-y]` | erase the event store (asks first) |
| `log [show [n] \| clear]` | trigger log (default 50 entries) |
| `trigger`, `i2c`, `led <color> [ms]`, `reboot` | photo, I2C scan, LED test, restart |
| `shell` | interactive device console |
| `raw <console command> [--timeout s]` | send any console command |

`-y` skips the confirmation prompt.

## Event export

```sh
reptrap events export                  # new events since the last export
reptrap events export --all all.csv    # everything stored
```

- The clock is synchronized first (`--no-sync` skips this). This lets the device correct its drift.
- Without a file name, the file is `reptrap_<mac>_<date>_<time>.csv` in the current folder. An existing
  file is never overwritten; `_2` is appended instead.
- The device moves its export mark only after the file is written, so an interrupted export is simply
  repeated next time. If there is nothing new, no file is written.
- If the store overwrote events before they were exported, the tool warns how many are missing.

Keep all export files: together they are the complete record. The CSV format is described in
[Event export (CSV)](../../docs/console.md#event-export-csv). The [viewer](../viewer/README.md) evaluates the files.
