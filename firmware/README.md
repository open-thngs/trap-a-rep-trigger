# RepTrap firmware (ESP-IDF)

Native ESP-IDF firmware (C17) for the RepTrap PCB (ESP32-S3-WROOM-1, 4× VL53L4CD).
It replaces the Toit firmware in `src/toit`; that code is kept only as a reference.

The device hangs **above a spot and looks down**. Each of the 4 time-of-flight sensors
learns its own background and reacts when something gets closer than that background.

Two use cases, selected with `config set mode <n>`:

| mode | what happens on a detection |
|---|---|
| `0` photo (default) | the camera is triggered; photos continue as a series as long as the animal stays |
| `1` count | no camera: every event is counted and stored with time, duration, sensors and height |
| `2` both | counts and takes photos |

## Build

Requires ESP-IDF ≥ 5.2. It was tested with v5.2.1.

```sh
cd firmware
idf.py set-target esp32s3     # once
idf.py build
```

Host unit tests (detector + config logic, needs gcc): `sh test/host/run.sh`

## Flash

1. **Insert the battery and switch the device on** (remove the magnet, or close JP1).
   USB only charges the battery; the ESP always runs from the battery.
2. Connect USB-C (native USB of the ESP32-S3, USB-Serial-JTAG).
3. If the board still runs the Toit firmware, erase it first:

```sh
idf.py -p COM4 erase-flash flash monitor
```

On later updates, use `idf.py -p COM4 flash monitor`. With USB connected the firmware stays
awake (service mode), so it is always flashable. The old Toit firmware can be restored from
`firmware-esp32s3.envelope`.

**Emergency download mode:** hold BOOT (SW1), tap RESET (SW2), then release BOOT.
Do not hold BOOT during a reset otherwise. GPIO0 is a strapping pin.

## Operation

### Setup after switching on

| LED | Meaning |
|---|---|
| white blinking (`setup_countdown_s`, default 3 s) | hands off |
| yellow | measuring the background (one sensor at a time) |
| 4 blinks, one per sensor | result per sensor, see below |
| 2× green | armed |

The device is usually switched on where it will stay, so the setup takes only a few seconds.
The walk test is not part of it; start it when needed (`walktest`, `reptrap walktest` or BLE
command `6`). During the walk test (`walktest_s`, default 60 s) the
LED is on while a sensor sees something: 1 red, 2 green, 3 blue, 4 yellow, several white. No
photo is taken (`walktest_cam` 1 changes that). At the end 2× green: armed again.

Result colors per sensor:

| Color | Kind | Threshold |
|---|---|---|
| green | `ground`: background measured reliably | 5 % quantile − margin |
| cyan | `open`: nothing in range (high mounting, pointing at the sky) | max range, or just below rare echoes |
| yellow | `edge`: ground at the edge of the range, seen only sometimes | closest echo − margin |
| red | `unstable` (movement during calibration) or sensor missing | conservative |
| magenta | `blocked`: margin does not fit (sensor covered) | detection off |

`margin = max(min_margin_mm, k_sigma × measured σ, margin_pct × distance)`. Close to the
ground the noise is small, so the margin is only a few mm and small animals are detected.
Far away, the margin grows with the noise.

### BOOT button

Inside the case, so only reachable when it is open (bench, service):

- **short:** result per sensor (4 blinks, as above)
- **hold 3 s** (LED turns magenta): full setup again, with countdown and BLE window

### Modes

- **Field mode** (no USB):
  - light sleep between measurements (wake < 1 ms)
  - BLE is on during setup, plus 10 min afterwards while a phone is connected
  - then BLE goes off (short restart; the sensors keep running and the baseline is kept)
- **Service mode** (USB connected): always awake, console and BLE.
- Plugging USB in switches to service mode and keeps the calibration.
- Unplugging USB runs a new setup, because the device is probably being placed now.
- `sleep` (console): field mode although USB is connected, e.g. for current measurements.
  Leave it with a 3 s BOOT press.

### Detection

1. Sensor INT wakes the ESP. **Focus is switched on immediately.**
2. The measurement is read and validated: range status 0 and distance < threshold.
   Then `confirm_count` more measurements (default 1) must also be below the threshold.
   In ULP mode single measurements occasionally jump 20–30 mm short; without confirmation
   this caused ~1 false photo per 2 minutes in a test, with confirmation none.
   For the confirmation only this sensor is restarted at once with a 20 ms interval, so it
   does not wait for the next regular measurement (measured: 22 ms instead of up to 140 ms at
   100 ms interval). Afterwards it returns to the normal interval.
3. After `focus_lead_ms` the shutter is pulsed. On a failed validation, focus is released
   without a photo, and the event is logged as `rejected`.
4. Series: a fresh presence check every `series_interval_ms`. A photo is taken while the
   animal is present, up to `series_max` per visit; after that the device waits until the
   area is clear.
5. An object that stays unchanged for `stale_after_min` (for example a fallen leaf) becomes
   the new background of that sensor.
6. Housekeeping every `temp_check_min`: if the chip temperature changed by ≥ `temp_delta_c`,
   or the baseline is older than `rebaseline_h`, the sensors are re-initialized and
   recalibrated. ST recommends this for ΔT > 8 °C. Sensors that currently see something keep
   their baseline.

### Counting mode

- **Every sensor counts on its own.** A sensor event starts with a confirmed detection
  under that sensor and ends when that sensor has seen only the background for
  `count_gap_ms` (default 1 s). Two small frogs under sensor 1 and sensor 3 are two events.
- **Animal wider than one sensor:** the sensors form a row 1-2-3-4. If a sensor event
  starts while a direct neighbour sees something at the same moment (within
  `count_merge_ms`, default 300 ms), both belong to the same animal. This covers a wide
  animal covering two sensors, and one that walks along the row.
  - Limitation: two animals under neighbouring sensors at exactly the same time are merged.
  - Every sensor event is stored anyway, so both numbers are available (`sensor events`
    and `animals`). Use `count_merge_ms 0` to never merge. The viewer can redo the merging
    afterwards with other settings (see "Viewing a counting export").
- The sensors only look down, so there is no direction.
- An object that stays unchanged for `stale_after_min` becomes the new background of that
  sensor. The event is marked `stale=1` so it can be filtered out.
- Fast animals need more samples. Switching from photo to a counting mode while on `eco`
  selects `balanced` (50 ms).
- Events are stored on their own flash partition: 16 bytes each, written immediately,
  about 130 000 events. When it is full, the oldest are overwritten.
- **Time:** there is no clock crystal. Set the time with `time set <unix seconds>` (or by
  BLE `0x701E`) when installing **and again before reading out**. The export then corrects
  the drift of the internal clock linearly between the two settings. After a power-off the
  clock restarts at 0; events of that period get times only after the next `time set`.
- **Read out:** `events` prints a summary, `events csv` the list (one line per sensor event):

```
device,nr,animal,first,start_utc,device_s,sensor,duration_ms,min_dist_mm,height_mm,stale
dc:54:75:f1:df:44,1,1,1,2026-12-21T16:05:12.34Z,1797869112.34,2,1450,212,48,0
dc:54:75:f1:df:44,2,1,0,2026-12-21T16:05:12.38Z,1797869112.38,3,1210,220,40,0
dc:54:75:f1:df:44,3,3,1,2026-12-21T16:07:40.02Z,1797869260.02,1,800,236,24,0
```

  - `device` = MAC address of the device.
  - `nr` = record number. It never changes, also not when old records are overwritten or after
    `events clear`, so the same event has the same number in every export.
  - `animal` = `nr` of the animal's first event; merged neighbour events share it. `first` = 1 on
    that first event. If the first event was overwritten already, `animal` is 0.
  - `height_mm` = background − closest distance (0 if the sensor saw no ground, max 255).
  - Lines are in the order the events ended.
- **Incremental export:** the device remembers up to which `nr` it was exported (in NVS, the
  "export mark"). `events csv new` lists only the events after the mark, `events mark <nr>` sets
  it (the PC tool does this only after the file is saved). `events info` prints first, last
  and mark, and how many records were overwritten before they were exported (`lost`).
  An animal can span two exports: its first event is in the earlier file (`first` = 1), the
  rest in the later one.
- `events clear` erases the store. The numbering continues, and the erased events do not count
  as lost.

### Speed profiles

| profile | interval / macro period | detection limit (noise) | current, whole device | 3000 mAh |
|---|---|---|---|---|
| `eco` (default) | 100 ms / 150 | sd ≈ 2 mm, threshold ≈ 4 mm above ground | ≈ 13 mA | ≈ 9 days |
| `balanced` | 50 ms / 150 | same | ≈ 26 mA | ≈ 4.5 days |
| `fast` | 20 ms / 150 | same | ≈ 64 mA | ≈ 2 days |
| `max` | 12 ms / 50 | sd ≈ 3 mm, threshold ≈ 6–7 mm | ≈ 55 mA | ≈ 2 days |
| for comparison | 100 ms / 30 | sd ≈ 4 mm | ≈ 5.6 mA | ≈ 20 days |
| for comparison | 200 ms / 150 | sd ≈ 2 mm | ≈ 6.6 mA | ≈ 17 days |

Current is calculated, not measured (the board cannot measure current or battery voltage):

- Sensors after ST AN5870 section 5.3 (2.8 V, full ROI, ±8 % typ.), with the ground in view:
  I [µA] = 1000 / interval [ms] × (1.6081 × macro_period + 90.503). Without a target in range
  (mounted too high) 0.8749 × macro_period + 62.298 instead, roughly 40 % less.
- Plus about 0.3 mA: ESP32-S3 light sleep 0.24 mA, AP2112K 0.055 mA, charger and Hall switch
  about 1 µA each. Each photo adds about 16 µAh (optocouplers ≈ 45 mA per channel for the
  0.5 s pulse), 1000 photos ≈ 16 mAh.
- 90 % of 3000 mAh usable; cold reduces it.
- To measure: multimeter (mA range) in series with the battery, or a lab supply / Nordic
  PPK2 at 3.7 V instead of the battery. Not via USB: USB only charges, and with USB the
  device does not sleep.

Speed limits of the sensor (measured): one measurement takes about 17–20 ms at macro period 150,
about 11 ms at 50 and less than 10 ms at 30. With a shorter interval every second measurement is
skipped (10 ms at macro 150 gives 19.7 ms), so 20 ms is the fastest with macro 150. `max` uses
12 ms with macro 50: faster than `fast`, a little less current, but more noise, so objects
must be a few mm taller. A 10-minute idle test with `max` gave no false photo.

Latency from object to shutter signal is the wait for the next measurement (0 … one
interval), plus the confirmation (`focus_lead_ms` runs at the same time):

| profile | confirmation | object → shutter signal |
|---|---|---|
| `eco` | restart at 20 ms: 22 ms (measured) | 23–123 ms |
| `balanced` | same | 23–73 ms |
| `fast` | next regular measurement ≈ 20 ms | ≈ 20–43 ms |
| `max` | next regular measurement ≈ 12 ms | ≈ 13–26 ms |

Every photo stores its latency (first measurement below the threshold → shutter signal) in
the log; `status` and `log` show last / mean / min / max, so settings can be compared. The
camera's own shutter lag comes on top: switch off its standby and use manual focus.

## PC tool `reptrap` (USB)

[`tools/reptrap`](tools/reptrap/reptrap.py) is a command line tool for the PC. It finds the
device on USB by itself and wraps the console commands below. It needs Python 3.8+.

```
pip install -e ./tools/reptrap     # once; installs the "reptrap" command (and pyserial)
# or without installing:  pip install pyserial  and  python tools/reptrap/reptrap.py <command>
```

```
reptrap list                          connected devices (port + MAC)
reptrap status                        mode, sensors, baselines, counters
reptrap mode [photo|count|both]       show / set the operating mode
reptrap calibrate [-c]                new background (-c: with countdown)
reptrap walktest [s]                  live view, prints every detection (Ctrl+C ends it)
reptrap tof [n] [--sensor k] [--target mm] [--raw]   per-sensor statistics (mean, sd, p5, signal)
reptrap factory-cal [--no-glass]      guided offset + cover glass crosstalk calibration, with checks
reptrap factory-cal --show | --clear  stored calibration values
reptrap time [sync]                   device clock vs PC / set it from the PC
reptrap events                        counting mode summary
reptrap events export [file.csv]      sync the clock, save the events since the last export
reptrap events export --all [file]    everything stored, also what was exported before
reptrap events clear                  erase the event store (asks first)
reptrap config [get [name]]           settings
reptrap config set <name> <value> ... change settings (mode / profile also take names)
reptrap log [show [n] | clear]        trigger log
reptrap trigger | i2c | led <color> | reboot
reptrap shell                         the interactive device console
reptrap raw <console command>         send any console command
```

With several devices connected, choose one with `--port COM5` or `--device dc:54:75:f1:df:44`.
Close other serial monitors first; only one program can use the port. With `-e` the command
always runs the file in the repository, so it stays in step with the firmware; a copy installed
without `-e` must be installed again after every update.

`events export` without a file name writes `reptrap_<mac>_<date>_<time>.csv` in the current
folder. An existing file is never overwritten (`_2` is appended). Only after the file is written
does the device move its export mark, so an interrupted export is simply repeated next time. If
there is nothing new, no file is written. If the store overwrote events before they were exported
(it holds about 130 000), the tool warns how many are missing. Keep all export files: together
they are the complete record.

### Viewing a counting export

Open [`tools/viewer/reptrap-viewer.html`](tools/viewer/reptrap-viewer.html) in a browser and drop
the CSV onto it. It works offline; the file is not uploaded anywhere. Left: files, views, filters;
right: the selected view (keys 1–3):

- **Übersicht**: totals split into small / large animals (adjustable height limit), activity over
  time or per hour of the day ("Tagesprofil"), the height distribution and events per sensor.
- **Zeitachse**: every sensor event on a zoomable timeline, one row per sensor (mouse wheel zooms,
  dragging moves, double click shows everything). Pointing at an event highlights all events of
  the same animal. "Ausschnitt als Zeitraum" turns the visible part into the time filter.
- **Tabelle**: animals or single sensor events, sortable.

Filters: time range, devices, sensors, size, minimum duration, stale events. Wrong values are
marked at the field and not applied; Enter applies a value. "Gefilterte CSV speichern" saves the
filtered events. The browser keeps the loaded files and all settings (localStorage), so the page
opens again where it was left; "Alles zurücksetzen" (click twice) removes both.

Several files can be loaded at once or added later ("Weitere Dateien hinzufügen", or drop more files):
consecutive exports and exports of several devices are combined, events contained in more than
one file count once. With several devices the timeline has one row per device and sensor. An
animal whose first event is in a file that is not loaded is shown but not counted (it was counted
in that file). Exports of older firmware (without `device` / `first`) still load.

"Tiere zusammenfassen" decides which sensor events are one animal. "wie vom Gerät" uses the
`animal` column. "hier neu berechnen" redoes it from the single sensor events with the same rule
as the firmware (a neighbour sensor saw something at most *Zeitfenster* before the event
started), but adjustable afterwards: time window, how far apart the sensors may be, a maximum
height difference, and devices standing side by side (sensor 4 of one next to sensor 1 of the
next; their clocks agree to about a second, hence the extra tolerance). The section shows both
counts for comparison.

### Live view and device settings

[`tools/live/reptrap-live.html`](tools/live/reptrap-live.html) is a separate page that shows the
four sensors live over USB, shows what the device does and operates it. Open it in **Chrome or Edge** (Web Serial; Firefox and Safari can't),
click "Gerät verbinden" and choose the RepTrap port. Close `reptrap`, `idf.py monitor` or any other
terminal on that port first. "Demo" (or `reptrap-live.html?demo`) shows simulated values without
a device. Left: connection, views (keys 1–5, `?tab=noise` / `?tab=sim` / `?tab=events` /
`?tab=device` opens one directly) and the display options of the current view; Space pauses.

The views come in two groups, and the stream follows the view:

| Group | Views | Device | Console command |
|---|---|---|---|
| **Live-Messung** | Live, Höhe & Rauschen, Simulation | sends every sample, **does not detect** and takes no photos | `live` |
| **Gerät** | Auslösungen, Einstellungen | **works as in the field** (detects, takes photos, counts) and reports every decision | `watch` |

Switching between the groups stops one command and starts the other (about half a second). The
pill at the top right always says which it is: "Live-Messung · Gerät löst nicht aus" or "Gerät
arbeitet normal". The device also returns to normal when the page is paused or closed (3 s without
keepalive) and after 10 minutes of `live`. If the browser slows the page down in the background,
the stream ends and starts again when the page is visible.

Valid for the live views: "Glättung" (mean of the last valid samples, default 5) and
"Auslöseschwelle", which moves the trigger threshold 2–10 mm up or down **on the page only**, to
try out a different margin before changing the device. The page remembers all options and the
last 60 s of samples in the browser: after closing or unplugging, the last recording is shown
again. "Alles zurücksetzen" (click twice) removes both.

**Live**

- **Draufsicht** (top view): one circle per sensor in the real row (40 mm apart). The circle is the
  sensor's measuring spot at the height of what it measures (18° cone: diameter = 2 × distance ×
  tan 9°), so an object makes it smaller. Color = distance, from 0 to "Größter Abstand". Default
  "automatisch": a step (100, 200, 300, 500, 1000, 1300 mm) just above the calibrated ground; it
  grows at once and shrinks only after 5 s, so it does not flicker. A fixed value is possible.
  "Farbskala" can spread the colors over the lowest 50 / 100 mm only, so a few mm of height become
  visible. Dashed:
  the ground spot from the calibration. Black ring: below the trigger threshold. Hatched: invalid
  measurement (with "Glättung", only when at least half of the samples are invalid).
- **Seitenansicht** (side view): the four cones down to the measured distance, ground (dashed) and
  threshold (dotted) from the calibration, height of an object.
- **Verlauf**: the last 10 s next to the two drawings, sensors 1–4 side by side from left to right
  as on the device, now at the top. Something walking along the row shows up as a diagonal, so
  the direction can be seen. "waagrecht" shows it across the page instead, one row per sensor.
- **Messwerte**: distance, height, status, sigma, signal, ambient light, ground, threshold, rate.

**Höhe & Rauschen** — one row per sensor:

- height above the calibrated ground over the last 10 s (every sample thin, smoothed thick), the
  threshold dotted, invalid samples as ticks at the bottom; the height axis is automatic (same
  steps and delay as above) or fixed ("Höhenachse bis");
- next to it the distribution of the last 30 s on the same height axis; bars above the threshold
  in black (these samples would trigger);
- the numbers: noise (sd), 99 % quantile, highest value, samples above the threshold, invalid
  samples, and how much room is left between the noise and the threshold. 4 or more samples in a
  row above the threshold count as an object and are left out of these numbers.

**Simulation** — computes from the live samples what the device would do, with the same
rules as the firmware (confirmation, series with presence check, counting events per sensor,
neighbours merged into one animal). The timeline stands upright like the device: camera, then
sensors 1–4 side by side, now at the top, the last 30 s downwards; next to it a log. Next to the
timeline are the settings that decide when it triggers (mode, confirmation, margin below the
ground, series, counting). "Übernehmen" (or Enter) stores them **in the device**; the stream
pauses for a moment, and the last 60 s are computed again with the new values, so the effect is
visible at once. Margin settings make the device measure the ground again (keep the area free).
Without a device (demo, saved recording) the same fields change the simulation only, with the
thresholds computed like the firmware does. The "Auslöseschwelle" display option applies too. Not
simulated: stale objects / re-baseline after minutes, and the shorter confirmation interval the
device uses with slow profiles (the live stream always runs at the profile interval).

**Auslösungen** — what the device really does, as it happens, in the same layout as the
simulation, so both can be compared: tiles (photos and series photos, rejected detections with
their reasons, counting events, animals, and the totals stored in the device), the upright
timeline (30 s, 2 min or 10 min; samples the device evaluated below the threshold, photos, series
photos, rejections, events with "Tier n", ground measured again), the trigger settings and a log
with the time of this computer. Times the page spent in the live views are marked "nicht
beobachtet". Settings changed here are stored in the device and work at once (`watch` stops for
the command and starts again). Use it to set up the device in the field or to find the best
trigger settings beforehand: hand or object under the device, then check photos and rejections.

**Einstellungen** — state (mode, measuring speed, temperature, photos and rejections, latency, counts,
clock; the state "bereit / Fotoserie läuft / …" as it happens) and the ground, noise, margin and threshold of each sensor; actions: measure the ground
again, test photo, set the clock to this computer's time; and all settings of the device, grouped,
with units, range checks and a help line for the field under the pointer (meaning, allowed range,
default). A dot marks values that differ from the default; "Alle auf Standard" (click twice) resets
them (`config reset`). Every command stops the stream briefly and starts it again.

The page uses the console commands `live`, `watch`, `config`, `status`, `time`, `calibrate` and `trigger`.

`watch` prints, besides `@I`/`@C`/`@B` as in `live` (t = ms since boot):

```
@W,t,state                 start (state: ready | calibrating | series | walktest), then @I, @C, @B x4
@H,t,state,active_mask     every second
@D,t,sensor,dist,status    a sample the device evaluated (normally only below the threshold)
@P,t,sensor,dist,thr,shutter_ms,confirm_ms                photo
@X,t,sensor,dist,thr,reason,d2                            rejected: status | distance | i2c | confirm
@S,t,sensor,dist,k   @F,t,n   @R,t,n                      series photo k, series full, series over
@Z,t,sensor + @B                                          unchanged object is the new background
@N,t_end,sensor,start,dur,min_mm,height_mm,first,stale,group,events,animals   counted event
@B x4                      after the header: ground measured again
@E,stopped | no keepalive | timeout
```

## Console (USB)

`idf.py -p COM4 monitor` (or any serial terminal on the USB-Serial-JTAG port, or `reptrap shell`),
then type `help`.

```
status                        mode, sensors, baselines, counters
mode [photo|count|both]       operating mode (same as config set mode 0/1/2)
i2c_scan                      expect 0x14 0x1e 0x28 0x32
tof [n] [sensor] [q]          live distance/status/sigma/signal/ambient; q: only timing + noise
live [max s]                  data stream for tools/live (@I/@C/@B/@L/@E lines), any key stops; '.' = keepalive
watch [max s]                 detection as usual, every decision as an @ line (tools/live, group Gerät); any key stops
calibrate [-c]                new baseline (-c: with countdown)
factory_cal [mm]              step 1: offset, flat target at mm (default 100) in front of all sensors
factory_cal xtalk <mm>        step 2 (cover glass only): crosstalk, flat target farther away (300..600 mm)
factory_cal show|clear        show / delete the stored per-sensor values (kept on config reset)
walktest [s | stop]           live view: LED on while a sensor detects (every single measurement, no confirmation)
trigger                       take a photo
config [get [name]]           list settings with range and help
config set <name> <value>     change (saved in NVS, sensor parameters trigger a recalibration)
config reset                  defaults
log [show [n]] | log clear    event log (accepted with latency / rejected with reason / series / calibrations / drift)
events [csv [new] | info | mark [nr] | clear]
                              counting mode: summary, CSV (all / since the export mark),
                              store and export state, set the export mark, erase
time [set <unix seconds>]     device clock (UTC); PowerShell: [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
led <color> [ms]              LED test
sleep                         field mode with USB connected
reboot                        restart with full setup
```

## BLE

Device name `RepTrap`, service `0x7017`. All values are bytes, not strings.

| Characteristic | Access | Format |
|---|---|---|
| `0x7018` command | write | 1 byte: `0` trigger, `1` calibrate (with countdown), `2` BLE off, `5` restart + setup, `6` walk test |
| `0x701C` status | read / notify | `[state, kind1, kind2, kind3, kind4, accepted u16 LE, rejected u16 LE, temp °C int8, sensor events u32 LE, animals u32 LE, mode, active sensor mask]` (20 bytes) |
| `0x701D` config | read / write | sequence of `[id, value_hi, value_lo]` (u16 big endian) |
| `0x701E` time | read / write | unix time (UTC) u32 LE; writing sets the device clock |

- State values: `0` ready, `1` calibrating, `2` series, `3` walk test.
- Kind values: `0` none, `1` ground, `2` open, `3` edge, `4` unstable, `5` blocked.

Config ids (see `components/rt_config/config_table.c`):

| id | parameter | id | parameter |
|---|---|---|---|
| A0 | signal_thresh_kcps | AD | profile |
| A1 | sigma_thresh_mm | AE | walktest_s |
| A2 | macro_period | AF | setup_countdown_s |
| A3 | inter_measurement_ms | B0 | led_in_field |
| A4 | min_margin_mm | B1 | roi |
| A5 | k_sigma_x10 | B2 | margin_pct_x10 |
| A6 | max_range_mm | B3 | max_sd_x10 |
| A7 | confirm_count | B4 | stale_band_mm |
| A8 | series_interval_ms | B5 | rebaseline_h |
| A9 | series_max | B6 | temp_check_min |
| AA | stale_after_min | B7 | temp_delta_c |
| AB | focus_lead_ms | B8 | walktest_cam |
| AC | shutter_pulse_ms | B9 | keepalive_s |
| BA | mode | BB | count_gap_ms |
| BC | count_merge_ms | | |

## Code structure

```
main/                app.c (state machine), cmds.c (console), ble.c (NimBLE)
components/
  rt_board           pin map (verified against pcb/rep-trap-pcb.kicad_pcb)
  rt_vl53            VL53L4CD ULP-mode driver
  rt_tof             4 sensors: XSHUT addressing, baseline, arming, factory calibration
  rt_detector        hardware independent logic (baseline classification, series) – host tested
  rt_config          parameters with ranges, NVS
  rt_triglog         event log (RAM ring, flushed to NVS in batches)
  rt_events          counting mode event store (own flash partition) + time correction
  rt_camera rt_led rt_power
test/host            unit tests (gcc)
tools/reptrap        PC command line tool (Python, pyserial)
tools/viewer         offline viewer for counting exports (page, viewer.css, viewer.js)
tools/live           live view, the device at work and its settings over USB (page, live.css, live.js, device.js; Web Serial)
tools/shared         look and helpers of both pages (ui.css, ui.js)
```

The ULP register table in `rt_vl53` was ported from
[liebman/vl53l4cd-ulp](https://github.com/liebman/vl53l4cd-ulp) (MIT/Apache-2.0), which itself
follows ST STSW-IMG034 / AN5870.

## Open points to verify on the hardware

- TIP/RING mapping of focus/shutter on the real camera (`trigger`).
- Noise and bias at 3/10/30/60 cm and "open", indoors and in sunlight (`tof 100`). Then tune
  `min_margin_mm`, `k_sigma_x10` and `max_range_mm`.
- Interference: one sensor alone vs. all four (`tof 100 1` vs. `tof 100`).
- Offset and crosstalk registers both work in ULP mode. Verified on a device with cover glass:
  uncalibrated, two sensors read ~30 mm short at 300 mm and reported phantom targets at
  5-24 mm towards an open ceiling. After `factory_cal 100` + `factory_cal xtalk 300` all four
  read 299-303 mm at 300 mm and nothing towards the ceiling. Doing the crosstalk step at the
  offset distance always gives ~0 kcps, hence two steps.
- Whether the level-low interrupt already ignores invalid measurements in ULP mode. The
  firmware validates anyway; this only affects how often `rejected` shows up.
- LED leakage during light sleep, and current per profile.

## Suggestions for the next PCB revision

- battery voltage divider to an ADC pin
- MCP73831 STAT to a GPIO
- 32 kHz crystal (more accurate sleep timing)
- a separate user button (BOOT is a strapping pin)
- test points on INT/FOCUS/SHUTTER for latency measurements
