# Archive: legacy firmware

Earlier RepTrap firmware: Toit and MicroPython. It is no longer maintained, and its CI workflows are
disabled. The current firmware is in [`firmware/`](../firmware/README.md).

The files keep their old layout below `archive/`. Paths in the scripts and workflows refer to the old
repository root, so run them from `archive/` or adjust the paths.

| Path | Content |
|---|---|
| `src/toit/` | Toit firmware (entry point `src/toit/src/komodo.toit`) |
| `src/micropython/` | MicroPython version |
| `firmware-esp32s3.envelope` | Toit firmware image, also used to restore Toit on a device |
| `komodo.snapshot` | compiled Toit app |
| `build-and-flash.sh` | Toit build and flash (port `COM19` and a Jaguar cache path are hard-coded) |
| `workflows/` | former CI workflows `toit.yml` and `micropython-rp2.yml` (inactive here) |

## Toit

Known issue: false triggers, typically right after the calibration.

Build and flash, from `archive/`:

```sh
toit.compile -w komodo.snapshot src/toit/src/komodo.toit
firmware -e firmware-esp32s3.envelope container install komodo komodo.snapshot
firmware -e firmware-esp32s3.envelope flash -p COM19 --baud 921600 --chip esp32s3
```

During development the app also ran with Jaguar: `jag flash -p COM19 --chip esp32s3`.

BLE service `0x7017` (all values are bytes):

| Characteristic | Content |
|---|---|
| `0x7018` command | `0` trigger, `1` calibrate, `2` stop BLE, `3` crosstalk calibration (production only), `4` firmware update, `5` reset |
| `0x701C` state | notify: `0` ready, `1` calibrating |
| `0x701D` config | `[type, value_hi, value_lo]`. Types: `A0` signal threshold, `A1` sigma threshold, `A2` time to measure, `A3` measure interval. **Experimental:** values are not range-checked, and a bad combination can make the sensor unresponsive until the firmware is flashed again. |
| `0x7019`–`0x701B` | firmware update data, CRC32, file length |

BLE starts only when USB-C is connected at a reset. Command `2` stops it.

## MicroPython

- `main.py` imports `app.py`.
- `sync.sh` and `commands.txt` copy the files with `mpremote`. The ports `COM10` and `COM19` are hard-coded.
- The former workflow built an RP2040 image with board definition `board/REPTRAP`. The pin numbers in
  the Python files, however, are those of the ESP32-S3 board.

Sensor calibration (only with a cover glass): mount the sensor 10 cm above a white sheet of paper, then run:

```python
import calibrator
calibrator.calibrate()
```
