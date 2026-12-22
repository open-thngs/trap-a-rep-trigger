# RepTrap

A camera trigger and counter for small and cold-blooded animals such as frogs and lizards. Passive
infrared detectors often miss these animals. RepTrap is [Openthing 2](https://www.open-things.de/thing-2.html).

The device hangs above a spot and looks down with four time-of-flight distance sensors. Each sensor
learns the distance to its background. When something comes closer than that background, the device
triggers a connected camera, counts the animal, or both.

![RepTrap](img/reptrap_06.jpg)

## Features

- **Height detection:** reacts to height above the ground, not to heat or motion. The threshold
  adapts to each sensor's measured noise, so animals a few mm tall can be detected close to the ground.
- **Photo series:** the device focuses at once, then validates the detection before the shutter fires.
  It keeps taking photos while the animal stays.
- **Counting:** sensor events and animals are stored with time, duration, sensor and height, then
  exported as CSV.
- **Battery operation:** single 18650 cell, light sleep between measurements; speed profiles trade
  reaction time against runtime.
- **Configuration:** over USB (console, PC tool, browser page) or BLE.

## Components

| Component | Purpose |
|---|---|
| [`firmware/`](firmware/README.md) | ESP-IDF firmware (C) for the ESP32-S3: detection, camera, counting, console, BLE |
| [`firmware/tools/reptrap`](firmware/tools/reptrap/README.md) | PC command line tool (Python): status, settings, calibration, event export |
| [`firmware/tools/live`](firmware/tools/live/README.md) | browser page (Web Serial): live sensors, the device at work, settings |
| [`firmware/tools/viewer`](firmware/tools/viewer/README.md) | browser page: evaluate counting exports offline |
| [`pcb/`](pcb/README.md) | KiCad board, pin map, manufacturing data |
| [`housing/`](housing/README.md) | 3D data of the case, window and switch |

## Getting started

You need a RepTrap board with a charged 18650 cell, a USB-C cable and a camera with a 3.5 mm remote
release.

1. **Build and flash** the firmware. This needs ESP-IDF 5.2 or newer. See [Build](firmware/README.md#build) and [Flash](firmware/README.md#flash).
2. **Install the PC tool** (Python 3.8+):
   ```sh
   pip install -e firmware/tools/reptrap
   reptrap status
   ```
3. **Calibrate once** per device, and again after adding a cover glass:
   ```sh
   reptrap factory-cal
   ```
4. **Choose the mode and test it.**
   - Set the mode with `reptrap mode photo|count|both`.
   - Open the [live page](firmware/tools/live/README.md) in Chrome or Edge to watch detections and tune
     the trigger settings.
5. **Install in the field:** remove the magnet where the device will stay, and wait for 2× green.
   - [Operation](firmware/docs/operation.md) explains the LED codes and what the device does.
   - For counting, set the clock (`reptrap time sync`) when installing and before exporting.

Further reference: [configuration](firmware/docs/configuration.md), [USB console](firmware/docs/console.md), [BLE](firmware/docs/ble.md).

## Repository structure

```
firmware/            current firmware, its docs (firmware/docs) and tools (firmware/tools)
pcb/                 KiCad project
housing/             case 3D data
img/                 photos and renders
archive/             legacy Toit and MicroPython firmware, not maintained (see archive/README.md)
.github/workflows/   CI, see below
.kibot/, kibot.yml   KiBot output definitions for the PCB
LICENSES/, .reuse/   license texts and REUSE metadata
```

`platformio.ini`, `include/` and `lib/` are unused PlatformIO template files.

## Continuous integration

| Workflow | Runs on | Does |
|---|---|---|
| [`reuse.yml`](.github/workflows/reuse.yml) | every push and pull request | REUSE license compliance check |
| [`kibot.yml`](.github/workflows/kibot.yml) | manual, push with tag `pcb*` / path `pcb/**` | PCB manufacturing data ([details](pcb/README.md#manufacturing-data-kibot)) |
| [`release.yml`](.github/workflows/release.yml) | tags `v*.*`, `v*.*.*` | GitHub release; also dispatches workflows named `KiBot` and `PlatformIO`, which do not exist under these names |

The ESP-IDF firmware is not built by CI.

## License

The repository follows [REUSE](https://reuse.software). Each file's license is in its `.license`
file or in [`.reuse/dep5`](.reuse/dep5):

| Files | License |
|---|---|
| `firmware/`, `archive/src/` | GPL-3.0-or-later |
| `firmware/components/rt_vl53/vl53_ulp_config.inc` | MIT |
| `pcb/`, images, housing | CERN-OHL-P-2.0 |
| this README, the READMEs in `pcb/`, `housing/` and `archive/` | CC-BY-SA-4.0 |
| configuration files | CC0-1.0 |

License texts are in [`LICENSES/`](LICENSES).

## Photos and screenshots

<img src="img/_DSC0569_small.jpg" width="24%"> <img src="img/_DSC0587_small.jpg" width="24%"> <img src="img/_DSC0599_small.jpg" width="24%"> <img src="img/_DSC0632_small.jpg" width="24%">

<img src="firmware/tools/live/screenshots/events.png" width="49%"> <img src="firmware/tools/viewer/screenshots/overview.png" width="49%">

Left: the [live page](firmware/tools/live/README.md) showing what the device does. Right: the [counting viewer](firmware/tools/viewer/README.md). Both screenshots use example data.
