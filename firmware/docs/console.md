# USB console

The firmware has a command console on the native USB port (USB-Serial-JTAG, 115200 baud). The prompt
is `reptrap>`. You can open it in any of these ways:

```sh
idf.py -p COM4 monitor        # from firmware/
reptrap shell                 # PC tool, finds the port by itself
```

Any other serial terminal also works. Only one program can use the port at a time.

`help` lists all commands. Arguments in `[ ]` are optional.

## Commands

| Command | Purpose |
|---|---|
| `status` | mode, state, profile, temperature, photo and count counters, latency, and the baseline of each sensor |
| `mode [photo\|count\|both]` | show or set the operating mode (same as `config set mode 0/1/2`) |
| `config [get [name] \| set <name> <value> \| reset]` | settings, see [Configuration](configuration.md) |
| `calibrate [-c]` | measure a new baseline for all sensors (`-c`: with the hands-off countdown) |
| `walktest [seconds \| stop]` | the LED lights while a sensor detects something. Every single measurement counts, without confirmation, and no photo is taken. |
| `trigger` | take a photo (focus, then shutter) |
| `log [show [n] \| clear]` | trigger log: accepted photos with latency, rejections with reason, series, calibrations, drift |
| `events [csv [new] \| info \| mark [nr] \| clear]` | counting mode event store, see [Event export](#event-export-csv) |
| `time [set <unix seconds>]` | device clock (UTC) |
| `tof [samples] [sensor 1-4] [q]` | raw measurements (default 20 per sensor), then timing and noise. `q` prints the summary only. |
| `i2c_scan` | list I2C devices; expected: `0x14 0x1e 0x28 0x32` |
| `factory_cal [mm] \| xtalk <mm> \| show \| clear` | offset and cover-glass crosstalk calibration, see [Factory calibration](#factory-calibration) |
| `live [max seconds]` | stream of every sample for the [live page](../tools/live/README.md); detection is off (default limit 600 s) |
| `watch [max seconds]` | detection runs as usual and every decision is reported (no limit by default) |
| `led <color> [ms]` | LED test: `off red green blue yellow cyan magenta white` |
| `sleep` | field mode (light sleep) although USB is connected; a 3 s BOOT press leaves it |
| `reboot` | restart with full setup |

Setting the clock from PowerShell:

```powershell
reptrap time sync
# or in the console:  time set <output of [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()>
```

## Factory calibration

Calibrate each device once, and again whenever a cover glass is added. The values are stored per
sensor and kept on `config reset`. A constant offset does not affect detection, because thresholds are
relative to each sensor's own baseline. Crosstalk from a cover glass does affect it: the sensors read
too short and may report phantom targets.

1. `factory_cal 100`: put a flat, light target 100 mm in front of all sensors. This step measures the offset.
2. `factory_cal xtalk 300`: only needed with a cover glass. Use a flat target farther away (300–600 mm).
   This step measures the crosstalk. It must use a different distance than step 1, because at the
   same distance the crosstalk always comes out as about 0.

`factory_cal show` prints the stored values and `factory_cal clear` deletes them.
`reptrap factory-cal` runs both steps with prompts and checks.

## Event export (CSV)

The counting mode stores every sensor event in its own flash partition. [Counting mode](operation.md#counting-mode)
explains how sensor events and animals are formed. The `events` subcommands are:

| Command | Output |
|---|---|
| `events` | summary |
| `events csv` | all stored events |
| `events csv new` | only the events after the export mark |
| `events mark <nr>` | set the export mark |
| `events info` | first, last and mark, plus `lost` (events overwritten before they were exported) |
| `events clear` | erase the store; the numbering continues, and erased events do not count as lost |

```
device,nr,animal,first,start_utc,device_s,sensor,duration_ms,min_dist_mm,height_mm,stale
dc:54:75:f1:df:44,1,1,1,2026-12-21T16:05:12.34Z,1797869112.34,2,1450,212,48,0
dc:54:75:f1:df:44,2,1,0,2026-12-21T16:05:12.38Z,1797869112.38,3,1210,220,40,0
```

| Column | Meaning |
|---|---|
| `device` | MAC address of the device |
| `nr` | record number. It never changes, also not after overwriting or `events clear`. |
| `animal` | `nr` of the animal's first event. Merged neighbour events share it. 0 if that first event was overwritten. |
| `first` | 1 on the animal's first event |
| `start_utc`, `device_s` | start time. It is corrected for clock drift between two `time set` calls; see [Counting mode](operation.md#counting-mode). |
| `sensor` | 1–4 |
| `duration_ms`, `min_dist_mm` | duration and closest distance |
| `height_mm` | background minus the closest distance (0 without ground, at most 255) |
| `stale` | 1 if the object stayed unchanged and became background |

Lines are in the order the events ended. An animal can span two exports: its first event
(`first` = 1) is in the earlier file. The [PC tool](../tools/reptrap/README.md) exports
incrementally, and the [viewer](../tools/viewer/README.md) combines several files.

## Data streams

`live` and `watch` print machine-readable lines that start with `@`. Both stop on any key except `.`.
Once a `.` has arrived, the stream also stops after 3 s without another one (keepalive). The last
line is `@E,<reason>`, where the reason is `stopped`, `no keepalive` or `timeout` (`live` also sends `no sensor`).

Header, sent by both streams:

```
@I,interval_ms,macro_period,present_mask,pitch_mm,fov_deg_x10
@C,mode,confirm_count,series_interval_ms,series_max,count_gap_ms,count_merge_ms
@B,sensor,kind,valid_pct,mean_mm,sd_x10,low_mm,margin_mm,threshold_mm      (once per sensor)
```

`kind` is `ground`, `open`, `edge`, `unstable` or `blocked` (see [Setup](operation.md#setup-after-switching-on)).

`live` then sends one line per sample. `t` is in ms since the stream started.

```
@L,sensor,t,dist_mm,status,sigma_mm,signal_kcps,ambient_kcps
```

`watch` starts with `@W,t,state` before the header. After that, `t` is in ms since boot and
`state` is `ready`, `calibrating`, `series` or `walktest`. The lines it sends are:

```
@H,t,state,active_mask                         every second
@D,t,sensor,dist_mm,status                     a sample the device evaluated (normally only below the threshold)
@P,t,sensor,dist_mm,thr_mm,shutter_ms,confirm_ms
                                               photo
@X,t,sensor,dist_mm,thr_mm,reason,d2_mm        rejected; reason: status | distance | i2c | confirm
@S,t,sensor,dist_mm,k                          series photo number k
@F,t,n                                         series full: pause until the area is clear
@R,t,n                                         series over, area clear
@Z,t,sensor                                    unchanged object becomes the background (followed by @B)
@N,t_end,sensor,start,dur_ms,min_mm,height_mm,first,stale,group,events,animals
                                               counted sensor event, with the stored totals
@B,...                                         after the header: the ground was measured again
```
