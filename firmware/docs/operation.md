# Operation

How the firmware behaves in the field: setup, modes, detection, counting and speed profiles.
[Configuration](configuration.md) lists the setting names used here.

## Setup after switching on

The device is switched on (magnet removed) where it will stay, so the setup takes a few seconds:

| LED | Meaning |
|---|---|
| white blinking (`setup_countdown_s`, default 3 s) | hands off |
| yellow | measuring the background, one sensor at a time |
| 4 blinks, one per sensor | result per sensor, see below |
| 2× green | armed |

Result per sensor:

| Color | Kind | Threshold |
|---|---|---|
| green | `ground`: background measured reliably | 5 % quantile − margin |
| cyan | `open`: nothing in range (high mounting, pointing at the sky) | `max_range_mm`, or just below rare echoes |
| yellow | `edge`: ground at the edge of the range, seen only sometimes | closest echo − margin |
| red | `unstable` (movement during calibration) or sensor missing | conservative |
| magenta | `blocked`: the margin does not fit (sensor covered) | detection off |

`margin = max(min_margin_mm, k_sigma × measured sigma, margin_pct × distance)`. Close to the ground the
noise is small, so the margin is only a few mm and small animals are detected. Farther away the
margin grows with the noise.

**Walk test.** It is not part of the setup. Start it when needed with `walktest`, `reptrap walktest`
or BLE command `6`. For `walktest_s` seconds the LED shows which sensor sees something: 1 red, 2 green,
3 blue, 4 yellow, several white. No photo is taken unless `walktest_cam` is 1. It ends with 2× green.

## BOOT button

The BOOT button is inside the case.

- **Short press:** shows the result per sensor (4 blinks, as above).
- **Hold for 3 s** (the LED turns magenta): runs the full setup again, with the countdown and the BLE window.

GPIO0 is a strapping pin. Holding it during a reset starts the download mode ([Flash](../README.md#flash)).

## Field mode and service mode

| | Field mode (no USB) | Service mode (USB connected) |
|---|---|---|
| Sleep | light sleep between measurements (wake < 1 ms) | always awake |
| Console | – | yes |
| BLE | during setup, then 10 min while a phone is connected | yes |

- Plugging USB in switches to service mode and keeps the calibration.
- Unplugging USB runs a new setup, because the device is probably being placed now.
- When the BLE window ends, the device restarts briefly to switch BLE off. The sensors and the baseline are kept.
- `sleep` (console) enters field mode with USB connected, for example to measure current.
  A 3 s BOOT press leaves it.

## Detection

1. A sensor interrupt wakes the ESP32-S3, and **focus is switched on immediately**.
2. The firmware reads the measurement and checks it: range status 0, and distance below the threshold.
3. Then `confirm_count` more measurements (default 1) must also be below the threshold. Only this
   sensor is restarted, with a 20 ms interval, so the confirmation does not wait for the next regular
   measurement (measured: 22 ms instead of up to 140 ms at a 100 ms interval).
   - Why: in ULP mode single measurements occasionally read 20–30 mm short. Without confirmation, a
     test gave about one false photo every 2 minutes; with confirmation, none.
4. After `focus_lead_ms` the shutter is pulsed. If the check fails, focus is released without a photo
   and the event is logged as `rejected`.
5. **Series:** every `series_interval_ms` a fresh presence check runs, and a photo is taken while the
   animal is present, up to `series_max` per visit. After that the device waits until the area is clear.
6. **New background:** an object that stays unchanged for `stale_after_min` (for example a fallen leaf)
   becomes the new background of that sensor.
7. **Housekeeping**, every `temp_check_min`: if the chip temperature changed by at least `temp_delta_c`,
   or the baseline is older than `rebaseline_h`, the sensors are re-initialized and recalibrated (ST
   recommends this for ΔT > 8 °C). Sensors that currently see something keep their baseline.

## Counting mode

`mode` 1 (count) or 2 (photo and count).

- **Every sensor counts on its own.** A sensor event starts with a confirmed detection and ends after
  `count_gap_ms` (default 1 s) without one. Two frogs under sensors 1 and 3 are two events.
- **One animal, several sensors.** The sensors form a row 1-2-3-4. If a sensor event starts while a
  direct neighbour has seen something within `count_merge_ms` (default 300 ms), both events belong to
  the same animal. This covers a wide animal and one walking along the row.
  - Limitation: two animals under neighbouring sensors at the same moment are merged.
  - Both numbers are stored (`sensor events`, `animals`). `count_merge_ms 0` never merges, and the
    [viewer](../tools/viewer/README.md) can redo the merging later with other rules.
- The sensors only look down, so there is no direction.
- Events that became background (`stale_after_min`) are marked `stale=1`.
- Fast animals need more samples. Switching from photo mode to a counting mode on `eco` selects `balanced`.
- **Storage:** an own flash partition holds about 130 000 events of 16 bytes each, written immediately.
  When it is full, the oldest events are overwritten.
- **Time:** the board has no clock crystal. Set the time when installing **and again before reading out**,
  with `reptrap time sync`, `time set <unix seconds>` or BLE `0x701E`. The export then corrects the drift
  linearly between the two settings. After a power-off the clock restarts at 0, and events of that
  period get times only after the next `time set`.
- **Read out:** `reptrap events export`. The format is described in [Event export](console.md#event-export-csv).

## Speed profiles

| `profile` | Interval / macro period | Noise (sd), threshold above ground | Current (whole device) | 3000 mAh |
|---|---|---|---|---|
| `eco` (default) | 100 ms / 150 | ≈ 2 mm, ≈ 4 mm | ≈ 13 mA | ≈ 9 days |
| `balanced` | 50 ms / 150 | same | ≈ 26 mA | ≈ 4.5 days |
| `fast` | 20 ms / 150 | same | ≈ 64 mA | ≈ 2 days |
| `max` | 12 ms / 50 | ≈ 3 mm, ≈ 6–7 mm | ≈ 55 mA | ≈ 2 days |
| custom, for comparison | 100 ms / 30 | ≈ 4 mm | ≈ 5.6 mA | ≈ 20 days |
| custom, for comparison | 200 ms / 150 | ≈ 2 mm | ≈ 6.6 mA | ≈ 17 days |

**Current is calculated, not measured.** The board cannot measure current or battery voltage.

- Sensors: ST AN5870 §5.3, with the ground in view:
  I [µA] = 1000 / interval [ms] × (1.6081 × macro_period + 90.503).
  Without a target in range: 0.8749 × macro_period + 62.298, about 40 % less.
- About 0.3 mA comes on top: ESP32-S3 light sleep 0.24 mA, AP2112K 0.055 mA.
- Each photo adds about 16 µAh (optocouplers for the 0.5 s pulse).
- The battery estimate assumes 90 % of 3000 mAh is usable; cold reduces it.
- To measure: put a multimeter in series with the battery, or use a lab supply or Nordic PPK2 at 3.7 V.
  USB does not work for this, because with USB the device does not sleep.

**Sensor speed** (measured): one measurement takes about 17–20 ms at macro period 150, about 11 ms at
50 and under 10 ms at 30. With a shorter interval, every second measurement is skipped, so 20 ms is
the fastest interval at macro period 150. `max` is faster than `fast` and draws a little less current,
but objects must be a few mm taller. A 10-minute idle test with `max` gave no false photo.

**Latency** from object to shutter signal is the wait for the next measurement (0 to one interval)
plus the confirmation. `focus_lead_ms` runs during the confirmation:

| `profile` | Confirmation | Object → shutter signal |
|---|---|---|
| `eco` | restart at 20 ms: 22 ms (measured) | 23–123 ms |
| `balanced` | same | 23–73 ms |
| `fast` | next regular measurement, ≈ 20 ms | ≈ 20–43 ms |
| `max` | next regular measurement, ≈ 12 ms | ≈ 13–26 ms |

Every photo logs its latency (first measurement below the threshold → shutter signal). `status` and
`log` show the last, mean, minimum and maximum. The camera's own shutter lag comes on top: switch off
its standby and use manual focus.
