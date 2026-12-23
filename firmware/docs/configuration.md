# Configuration

All settings are integers stored in NVS. They survive a restart and a firmware update; `config reset`
restores the defaults. The source of truth is
[`components/rt_config/config_table.c`](../components/rt_config/config_table.c).

```sh
config get                         # all settings with range, default and help
config get confirm_count
config set confirm_count 2
config reset
```

Other ways to change them:

- [`reptrap config set`](../tools/reptrap/README.md). It also accepts names for `mode` and `profile`.
- The settings view of the [live page](../tools/live/README.md).
- The BLE config characteristic, using the IDs below ([BLE](ble.md)).

**Recal:** changing a setting marked "yes" re-initializes the sensors and measures a new baseline.
Keep the area under the device free while that happens.

Values marked ×10 are stored in tenths. For example, `k_sigma_x10 20` means k = 2.0.

## Operation

| Name | Default | Range | Recal | BLE | Meaning |
|---|---|---|---|---|---|
| `mode` | 0 | 0–2 | yes | BA | 0 photo, 1 count (no camera), 2 both |
| `profile` | 0 | 0–4 | yes | AD | 0 eco (100 ms), 1 balanced (50 ms), 2 fast (20 ms), 3 custom, 4 max (12 ms, macro period 50) |

- Setting `profile` 0–2 also sets `inter_measurement_ms` and resets `macro_period` to 150. Profile 4 sets 12 ms and 50.
- Setting `inter_measurement_ms` or `macro_period` directly switches `profile` to 3 (custom).
- Switching `mode` from photo to a counting mode while `profile` is eco also selects balanced.

The [speed profiles](operation.md#speed-profiles) section compares current draw and latency for each profile.

## Sensor (ULP mode)

| Name | Default | Range | Recal | BLE | Meaning |
|---|---|---|---|---|---|
| `inter_measurement_ms` | 100 | 10–60000 | yes | A3 | measuring interval |
| `macro_period` | 150 | 1–200 | yes | A2 | integration time; higher means less noise and more current |
| `sigma_thresh_mm` | 45 | 1–16383 | yes | A1 | maximum sigma of a valid measurement |
| `signal_thresh_kcps` | 1600 | 1–16383 | yes | A0 | minimum signal of a valid measurement |
| `roi` | 16 | 4–16 | yes | B1 | SPAD array width (16 = full 18° field of view) |

## Detection

| Name | Default | Range | Recal | BLE | Meaning |
|---|---|---|---|---|---|
| `min_margin_mm` | 3 | 1–500 | yes | A4 | minimum margin below the background |
| `k_sigma_x10` | 20 | 0–200 | yes | A5 | margin = k × measured sigma (×10) |
| `margin_pct_x10` | 0 | 0–500 | yes | B2 | extra margin in % of the distance (×10) |
| `max_range_mm` | 1300 | 10–4000 | yes | A6 | threshold if no ground is in range |
| `max_sd_x10` | 150 | 1–5000 | yes | B3 | maximum sigma of a stable background, in mm (×10) |
| `confirm_count` | 1 | 0–5 | no | A7 | extra measurements that must confirm a detection |

The margin is `max(min_margin_mm, k_sigma × sigma, margin_pct × distance)`. The threshold is the
background minus the margin. See [Detection](operation.md#detection).

## Photos and camera

| Name | Default | Range | Recal | BLE | Meaning |
|---|---|---|---|---|---|
| `series_interval_ms` | 3000 | 200–60000 | no | A8 | photo interval while the animal is present |
| `series_max` | 20 | 1–1000 | no | A9 | photos per series |
| `focus_lead_ms` | 10 | 0–2000 | no | AB | focus before the shutter |
| `shutter_pulse_ms` | 500 | 10–5000 | no | AC | shutter pulse length |
| `keepalive_s` | 0 | 0–3600 | no | B9 | periodic focus pulse that keeps the camera awake (0 = off) |

## Counting

| Name | Default | Range | Recal | BLE | Meaning |
|---|---|---|---|---|---|
| `count_gap_ms` | 1000 | 100–60000 | no | BB | a sensor event ends after this long without a detection |
| `count_merge_ms` | 300 | 0–5000 | no | BC | a neighbour detection within this time belongs to the same animal (0 = never merge) |

## Background and housekeeping

| Name | Default | Range | Recal | BLE | Meaning |
|---|---|---|---|---|---|
| `stale_after_min` | 10 | 0–1440 | no | AA | an unchanged object becomes the new background (0 = off) |
| `stale_band_mm` | 8 | 1–200 | no | B4 | distance band that counts as unchanged |
| `rebaseline_h` | 6 | 0–168 | no | B5 | periodic new baseline (0 = off) |
| `temp_check_min` | 30 | 1–1440 | no | B6 | housekeeping interval |
| `temp_delta_c` | 8 | 1–50 | no | B7 | temperature change that triggers a sensor re-init |

## Setup and LED

| Name | Default | Range | Recal | BLE | Meaning |
|---|---|---|---|---|---|
| `setup_countdown_s` | 3 | 0–120 | no | AF | hands-off countdown before the calibration |
| `walktest_s` | 60 | 0–3600 | no | AE | walk test duration |
| `walktest_cam` | 0 | 0–1 | no | B8 | 1 = trigger the camera during the walk test |
| `led_in_field` | 0 | 0–1 | no | B0 | 1 = flash the LED on photos in field mode |

## Factory calibration

The offset and cover-glass crosstalk values from `factory_cal` are stored per sensor. They are not
settings and survive `config reset`. See [Console: factory calibration](console.md#factory-calibration).
