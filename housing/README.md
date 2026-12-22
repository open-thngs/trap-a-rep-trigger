# Housing

3D data of the RepTrap case. The date prefix (YYMMDD) marks the design version. The `240506` files
are the newer case and window.

| File | Content |
|---|---|
| `rep-trap-gehaeuse_240506.stp`, `.pdf` | case, version 2024-05-06 (STEP, drawing) |
| `rep-trap-scheibe_240506.pdf`, `rep-trap-scheibe.pdf` | window (cover glass) drawings |
| `glass.stl` | window |
| `240319_Gehaeuse.stl`, `.stp` | case, version 2024-03-19 |
| `240319_technische-zeichnung.pdf` | technical drawing, version 2024-03-19 |
| `240319_Schalter.stl`, `240319_Schalterhalter.stl`, `schalter.step` | switch and switch holder (magnet) |
| `240530needles.stl` | needles, version 2024-05-30 |
| `calibration-station.3mf` | print file of a calibration station |
| `magnet-sensor-height.jpg` | height of the switch magnet above the PCB (8.3 mm) |

The magnet switches the device off; see [Hardware overview](../pcb/README.md#hardware-overview).
For a device with a window, run the [factory calibration](../firmware/docs/console.md#factory-calibration).
