# Counting viewer

[`reptrap-viewer.html`](reptrap-viewer.html) is an offline page that evaluates counting exports
(CSV from [`reptrap events export`](../reptrap/README.md#event-export)). Open the file in a browser and
drop one or more CSV files onto it. Nothing is uploaded, and no network connection is needed.

![Übersicht](screenshots/overview.png)

The page is in German. The look and helpers come from [`../shared`](../shared). The logic is in
`viewer.js` and the layout in `viewer.css`.

## Views

The left side holds files, views and filters. The right side shows one view (keys 1–3):

- **Übersicht:** totals split into small and large animals (adjustable height limit), activity over time
  or per hour of the day ("Tagesprofil"), the height distribution, and events per sensor.
- **Zeitachse:** every sensor event on a zoomable timeline, one row per sensor (and per device).
  - Mouse wheel zooms, dragging moves, and a double click shows everything.
  - Pointing at an event highlights all events of the same animal.
  - "Ausschnitt als Zeitraum" turns the visible part into the time filter.
- **Tabelle:** animals or single sensor events, sortable.

![Zeitachse](screenshots/timeline.png)

The screenshots show generated example data (three nights, 163 sensor events).

## Filters and saving

- Filters: time range, devices, sensors, size, minimum duration, stale events.
- Invalid values are marked at the field and not applied; Enter applies a value.
- "Gefilterte CSV speichern" saves the filtered events.
- The browser keeps the loaded files and all settings (localStorage), so the page reopens where it was
  left. "Alles zurücksetzen" (click twice) removes both.

## Several files

- Files can be loaded at once or added later ("Weitere Dateien hinzufügen", or drop more files).
- Consecutive exports and exports of several devices are combined. Events contained in more than one
  file count once.
- An animal whose first event is in a file that is not loaded is shown but not counted (that file counted it).
- Exports of older firmware, without `device` or `first`, still load.

## Merging events into animals

"Tiere zusammenfassen" decides which sensor events are one animal:

- **wie vom Gerät:** uses the `animal` column.
- **hier neu berechnen:** redoes the merging with the firmware's rule (a neighbour sensor saw something
  at most *Zeitfenster* before the event started), with adjustable parameters:
  - the time window
  - how far apart the sensors may be
  - a maximum height difference
  - devices standing side by side: sensor 4 of one next to sensor 1 of the next, with extra tolerance
    because their clocks agree only to about a second

The section shows both counts for comparison.
