# RepTrap firmware (ESP-IDF)

Native ESP-IDF firmware (C17) for the RepTrap PCB (ESP32-S3-WROOM-1, 4× VL53L4CD).
It replaces the Toit firmware in `src/toit`; that code is kept only as a reference.

The device hangs **above a spot and looks down**. Each of the 4 time-of-flight sensors
learns its own background. When something gets closer than the background, the camera
is triggered. Photos continue as a series as long as the animal stays.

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
| white blinking (`setup_countdown_s`, default 15 s) | hands off, align the device |
| yellow | measuring the background (one sensor at a time) |
| 4 blinks, one per sensor | result per sensor, see below |
| blue blinks | number of photos since start (max 10) |
| walk test (`walktest_s`, default 60 s) | each detection flashes **blue**, no photo (configurable) |
| 2× green | armed |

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

### BOOT button (field operation)

- **short:** status blinks (as above)
- **hold 3 s** (LED turns magenta): full setup again, with countdown and BLE window

### Modes

- **Field mode** (no USB):
  - light sleep between measurements (wake < 1 ms)
  - BLE is on during setup and walk test, plus 10 min afterwards while a phone is connected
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

### Speed profiles

| profile | interval | current (4 sensors, estimate) | 3000 mAh |
|---|---|---|---|
| `eco` (default) | 100 ms | ≈ 3.5 mA | ≈ 5 weeks |
| `balanced` | 50 ms | ≈ 7 mA | ≈ 2–3 weeks |
| `fast` | 20 ms | ≈ 18 mA | ≈ 1 week |

Latency from object to shutter signal is about half an interval, plus the measurement time,
plus `focus_lead_ms`. To keep camera latency low, switch off the camera's standby and use
manual focus.

## Console (USB)

`idf.py -p COM4 monitor` (or any serial terminal on the USB-Serial-JTAG port), then type `help`.

```
status                        mode, sensors, baselines, counters
i2c_scan                      expect 0x14 0x1e 0x28 0x32
tof [n] [sensor]              live distance/status/sigma/signal/ambient
calibrate [-c]                new baseline (-c: with countdown)
factory_cal [mm]              offset/crosstalk calibration, target at mm (default 100) in front of all sensors
walktest [s]                  walk test
trigger                       take a photo
config [get [name]]           list settings with range and help
config set <name> <value>     change (saved in NVS, sensor parameters trigger a recalibration)
config reset                  defaults
log [show [n]] | log clear    event log (accepted / rejected with reason / series / calibrations / drift)
led <color> [ms]              LED test
sleep                         field mode with USB connected
reboot                        restart with full setup
```

## BLE

Device name `RepTrap`, service `0x7017`. All values are bytes, not strings.

| Characteristic | Access | Format |
|---|---|---|
| `0x7018` command | write | 1 byte: `0` trigger, `1` calibrate (with countdown), `2` BLE off, `5` restart + setup, `6` walk test |
| `0x701C` status | read / notify | `[state, kind1, kind2, kind3, kind4, accepted u16 LE, rejected u16 LE, temp °C int8]` |
| `0x701D` config | read / write | sequence of `[id, value_hi, value_lo]` (u16 big endian) |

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
  rt_camera rt_led rt_power
test/host            unit tests (gcc)
```

The ULP register table in `rt_vl53` was ported from
[liebman/vl53l4cd-ulp](https://github.com/liebman/vl53l4cd-ulp) (MIT/Apache-2.0), which itself
follows ST STSW-IMG034 / AN5870.

## Open points to verify on the hardware

- TIP/RING mapping of focus/shutter on the real camera (`trigger`).
- Noise and bias at 3/10/30/60 cm and "open", indoors and in sunlight (`tof 100`). Then tune
  `min_margin_mm`, `k_sigma_x10` and `max_range_mm`.
- Interference: one sensor alone vs. all four (`tof 100 1` vs. `tof 100`).
- Whether the ULP mode honours the offset/crosstalk registers (`factory_cal`).
- Whether the level-low interrupt already ignores invalid measurements in ULP mode. The
  firmware validates anyway; this only affects how often `rejected` shows up.
- LED leakage during light sleep, and current per profile.

## Suggestions for the next PCB revision

- battery voltage divider to an ADC pin
- MCP73831 STAT to a GPIO
- 32 kHz crystal (more accurate sleep timing)
- a separate user button (BOOT is a strapping pin)
- test points on INT/FOCUS/SHUTTER for latency measurements
