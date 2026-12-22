# RepTrap firmware (ESP-IDF)

Native ESP-IDF firmware (C17) for the RepTrap PCB: an ESP32-S3-WROOM-1 with 4× VL53L4CD.

The device hangs **above a spot and looks down**. Each of the four time-of-flight sensors learns its
own background and reacts when something comes closer than that background.

| `mode` | On a detection |
|---|---|
| `0` photo (default) | triggers the camera, and keeps taking a series of photos while the animal stays |
| `1` count | no camera; every event is stored with time, duration, sensor and height |
| `2` both | counts and takes photos |

## Documentation

| Document | Content |
|---|---|
| [Operation](docs/operation.md) | setup and LED codes, BOOT button, field and service mode, detection, counting, speed profiles, current, latency |
| [Configuration](docs/configuration.md) | all settings with defaults, ranges and BLE IDs |
| [USB console](docs/console.md) | commands, factory calibration, event CSV format, `live` / `watch` data streams |
| [BLE](docs/ble.md) | service, characteristics, status layout |
| [reptrap](tools/reptrap/README.md) | PC command line tool: status, settings, calibration, event export |
| [Live page](tools/live/README.md) | browser page: live sensors, the device at work, settings |
| [Counting viewer](tools/viewer/README.md) | browser page: evaluate exported counting data |

## Build

Requires ESP-IDF 5.2 or newer (tested with v5.2.1).

```sh
cd firmware
idf.py set-target esp32s3     # once
idf.py build
```

Host unit tests for the detector, configuration and time-correction logic (needs gcc):

```sh
sh test/host/run.sh
```

## Flash

1. **Insert the battery and switch the device on**: remove the magnet, or close JP1. USB only charges
   the battery; the ESP32-S3 always runs from the battery.
2. Connect USB-C. This is the native USB of the ESP32-S3 (USB-Serial-JTAG), so no button is needed.
3. Flash. A board that still runs the old firmware must be erased once first:

```sh
idf.py -p COM4 erase-flash flash monitor     # first time, replaces the old firmware
idf.py -p COM4 flash monitor                 # updates
```

With USB connected the firmware stays awake (service mode), so it is always flashable. After flashing,
check that the `reptrap>` prompt appears. If the device stays silent, reset it once more:

```sh
python -m esptool --chip esp32s3 -p COM4 chip_id    # resets the chip afterwards
```

**Emergency download mode:** hold BOOT (SW1), tap RESET (SW2), release BOOT. Otherwise do not hold
BOOT during a reset: GPIO0 is a strapping pin.

## Code structure

```
main/                app_main.c, app.c (state machine), cmds.c (console), ble.c (NimBLE)
components/
  rt_board           pin map (verified against pcb/rep-trap-pcb.kicad_pcb)
  rt_vl53            VL53L4CD driver, ULP mode
  rt_tof             4 sensors: XSHUT addressing, baseline, arming, factory calibration
  rt_detector        hardware-independent logic (baseline classification, series), host tested
  rt_config          settings table with ranges, NVS storage
  rt_triglog         trigger log (RAM ring, flushed to NVS in batches)
  rt_events          counting event store (own flash partition) and time correction
  rt_camera          focus and shutter outputs
  rt_led             RGB LED
  rt_power           light sleep, USB (VBUS) detection, BOOT button, chip temperature
partitions.csv       nvs, phy_init, factory app (1.5 MB), events (2 MB)
test/host            unit tests (gcc)
tools/               PC tool and browser pages (see above); tools/shared holds the pages' common look
```

The ULP register table in `rt_vl53` is ported from
[liebman/vl53l4cd-ulp](https://github.com/liebman/vl53l4cd-ulp) (MIT/Apache-2.0), which follows ST
STSW-IMG034 / AN5870.

## Open points to verify on the hardware

- TIP/RING mapping of focus and shutter on a real camera (`trigger`).
- Noise and bias at 3/10/30/60 cm and "open", indoors and in sunlight (`tof 100`); then tune
  `min_margin_mm`, `k_sigma_x10` and `max_range_mm`.
- Interference between sensors: one sensor alone vs. all four (`tof 100 1` vs. `tof 100`).
- Whether the level-low interrupt already ignores invalid measurements in ULP mode. The firmware
  validates anyway; this only affects how often `rejected` appears.
- LED leakage during light sleep, and the real current per profile.

Verified: the offset and crosstalk registers both work in ULP mode. On a device with cover glass, two
uncalibrated sensors read about 30 mm short at 300 mm and saw phantom targets at 5–24 mm towards an open
ceiling. After `factory_cal 100` and `factory_cal xtalk 300`, all four read 299–303 mm at 300 mm and
saw nothing towards the ceiling.
