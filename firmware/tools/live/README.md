# Live page

[`reptrap-live.html`](reptrap-live.html) shows the four sensors live over USB, shows what the device
decides while it works, and changes its settings. It runs from the file system, with no installation
and no network.

![Live view](screenshots/live.png)

- **Browser:** Chrome or Edge. The page uses Web Serial, which Firefox and Safari do not support.
- **Device:** firmware with the console commands `live` and `watch`.

## Start

1. Open `reptrap-live.html`, click "Gerät verbinden" and choose the RepTrap port. First close
   `reptrap`, `idf.py monitor` and any other terminal on that port.
2. Without a device, use "Demo" (or open `reptrap-live.html?demo`) to see simulated values.

The page is in German. Keys:

| Key | Action |
|---|---|
| 1–5 | switch view |
| Space | pause |

`?tab=live|noise|sim|events|device` opens a view directly.

## Two modes

The stream follows the view:

| Group | Views | Device | Command |
|---|---|---|---|
| Live-Messung | Live, Höhe & Rauschen, Simulation | sends every sample, **does not detect** and takes no photos | `live` |
| Gerät | Auslösungen, Einstellungen | **works as in the field** and reports every decision | `watch` |

- Switching between the groups stops one command and starts the other (about half a second).
- The pill at the top right shows the current mode: "Live-Messung · Gerät löst nicht aus" or
  "Gerät arbeitet normal".
- The device returns to normal operation when the page is paused or closed (3 s without keepalive),
  and after 10 minutes of `live`.
- If the browser slows the page down in the background, the stream ends. It starts again when the
  page is visible.

Both line formats are documented in [Data streams](../../docs/console.md#data-streams).

## Views

**Live:**

- **Draufsicht:** one circle per sensor (40 mm apart). The circle is the measuring spot at the height of
  what the sensor sees: 18° cone, diameter = 2 × distance × tan 9°. Color shows distance.
  - Dashed circle: the calibrated ground. Black ring: below the threshold. Hatched: invalid measurement.
  - Below each value: the height above the ground (`+28 mm`), bold when below the threshold.
- **Seitenansicht:** the four cones, with ground (dashed), threshold (dotted) and object height.
- **Verlauf:** the last 10 s, sensors side by side as on the device, now at the top. Something walking
  along the row shows up as a diagonal. "waagrecht" shows one row per sensor instead.
- **Messwerte:** distance, height, status, sigma, signal, ambient light, ground, threshold and rate per sensor.

**Höhe & Rauschen.** One row per sensor:

- the height above ground over the last 10 s;
- its distribution over 30 s;
- noise figures: sd, 99 % quantile, highest value, share above the threshold, invalid samples, and the
  room left up to the threshold. Runs of 4 or more samples above the threshold count as objects and are
  left out of these figures.

![Simulation](screenshots/simulation.png)

**Simulation.** Applies the firmware's rules (confirmation, series, counting, merging neighbours) to
the live samples:

- It shows tiles, an upright timeline (camera, sensors 1–4, the last 30 s) and a log.
- The trigger settings next to it are stored **in the device** when you press "Übernehmen" or Enter.
  The last 60 s are then recomputed with the new values.
- Without a device, the settings change only the simulation.
- Not simulated: stale objects, and the faster confirmation the device uses with slow profiles.

![Auslösungen](screenshots/events.png)

**Auslösungen.** What the device really does, in the same layout as the simulation, so both can be
compared:

- tiles for photos, rejections with their reasons, events, animals, and the totals stored in the device;
- the timeline (30 s, 2 min or 10 min) and a log with the PC's time;
- times spent in the live views are marked "nicht beobachtet";
- settings changed here take effect at once.

Use this view to set up the device in the field or to find trigger settings: hold a hand or object
under the device, then check the photos and rejections.

![Einstellungen](screenshots/settings.png)

**Einstellungen.**

- **State:** mode, measuring speed, temperature, counters, latency, clock, and the ground, noise,
  margin and threshold of each sensor.
- **Actions:** measure the ground again, take a test photo, set the clock.
- **All settings:** grouped, with units, range checks and help. A dot marks values that differ from the
  default; "Alle auf Standard" resets them.

[Configuration](../../docs/configuration.md) explains each setting.

## Display options (live views)

- **Glättung:** mean of the last valid samples (default 5).
- **Auslöseschwelle:** moves the threshold 2–10 mm **on the page only**, to try a margin before changing the device.
- **Größter Abstand / Farbskala:** color scale. The automatic scale grows at once and shrinks only after 5 s.
- **Höhenachse bis:** height axis of "Höhe & Rauschen".

The browser keeps all options and the last 60 s of samples. After closing the page or unplugging the
device, the last recording is shown again. "Alles zurücksetzen" (click twice) removes both.

## Files

| File | Content |
|---|---|
| `reptrap-live.html` | layout |
| `live.js` | serial connection, streams, views, simulation |
| `device.js` | console commands, settings forms, the Einstellungen view |
| `live.css` | layout of the views |
| [`../shared`](../shared) | design system and helpers shared with the viewer (`ui.css`, `ui.js`) |

The page uses the console commands `live`, `watch`, `config`, `status`, `time`, `calibrate` and `trigger`.

The screenshots show the demo (Live, Simulation) and example data from a simulated device (Auslösungen, Einstellungen).
