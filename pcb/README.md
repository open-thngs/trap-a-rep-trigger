# RepTrap PCB

KiCad project of the RepTrap board: an ESP32-S3 with four VL53L4CD time-of-flight sensors, a
camera trigger output and a single 18650 cell.

![PCB, 3D view](../img/3ddescription.jpg)

## Files

| Path | Content |
|---|---|
| `rep-trap-pcb.kicad_pro`, `.kicad_pcb`, `.kicad_sch` | project, layout, top-level schematic |
| `main.kicad_sch`, `mcu.kicad_sch`, `psu_charging.kicad_sch`, `tof-array.kicad_sch` | schematic sheets |
| `components/` | symbols, footprints and 3D models of the parts |
| `production/` | pick-and-place files and IPC netlist |
| `bom/ibom.html` | interactive BOM |
| `datasheet/` | selected datasheets (VL53L4CD, audio jack, MAX6816) |
| `rep-trap-pcb.step`, `rep-trap-pcb 1.stl` | 3D model of the board |

## Hardware overview

- **MCU:** ESP32-S3-WROOM-1. Its native USB-C port (USB-Serial-JTAG) is used for flashing and for the console.
- **Sensors:** 4× VL53L4CD (18° field of view) in a row, 40 mm apart, on one I2C bus.
- **Camera:** focus and shutter drive ILD213T optocouplers to a 3.5 mm jack (J3).
- **Power:**
  - 18650 cell; MCP73831 charger; AP2112K regulator.
  - A DRV5032 Hall switch on the regulator enable works as the on/off switch: magnet present = off.
  - USB only charges the battery.
- **LED:** RGB, common anode (active low).
- **Buttons:** BOOT (SW1, GPIO0) and RESET (SW2).

There is no battery voltage measurement, no charger status input and no 32 kHz crystal.

## Pin map

As used by the firmware ([`rt_board`](../firmware/components/rt_board/include)):

| Function | GPIO | Notes |
|---|---|---|
| I2C SDA / SCL | 38 / 48 | 400 kHz; sensor addresses 0x14, 0x1E, 0x28, 0x32 |
| Sensor 1 XSHUT / INT | 47 / 21 | INT is open drain, active low |
| Sensor 2 XSHUT / INT | 17 / 18 | |
| Sensor 3 XSHUT / INT | 5 / 6 | |
| Sensor 4 XSHUT / INT | 8 / 7 | |
| Shutter / focus | 11 / 10 | active high (optocoupler) |
| LED R / G / B | 14 / 13 / 12 | active low |
| USB VBUS detect | 9 | high when USB is connected |
| BOOT button | 0 | strapping pin |

## Manufacturing data (KiBot)

`kibot.yml` imports the output definitions in [`.kibot/`](../.kibot): schematic and PCB documents,
BOMs, Gerbers, drill files, renders, STEP, DXF and boardview. The workflow
[`kibot.yml`](../.github/workflows/kibot.yml) runs KiBot on `pcb/rep-trap-pcb.kicad_pcb` and uploads
the results as the artifact `Automatic_outputs`. It runs when started manually or on a push (tag
`pcb*`, path `pcb/**`).

## Suggestions for the next revision

- a battery voltage divider to an ADC pin
- MCP73831 STAT to a GPIO
- a 32 kHz crystal, for more accurate sleep timing
- a separate user button (BOOT is a strapping pin)
- test points on INT, FOCUS and SHUTTER for latency measurements
