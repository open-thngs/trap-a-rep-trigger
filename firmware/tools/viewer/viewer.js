/* RepTrap Auswertung: offline viewer for "reptrap events export" CSV files.
 *
 * CSV columns: device,nr,animal,first,start_utc,device_s,sensor,duration_ms,min_dist_mm,height_mm,stale
 * (older exports have no device/first columns and numbers that are only unique within one file).
 *
 * Sections: state and saving · parsing and loading · merging into animals · filtering ·
 *           rendering (tiles, activity, timeline, histogram, sensors, table) · controls · start
 */
"use strict";
const { $, toast, css, esc } = ui;
const store = ui.store("reptrap-viewer");
const nf = new Intl.NumberFormat("de-DE");

/* ================================================================ state and saving */
const F_DEF = { from: null, to: null, offDevices: [], sensors: [1, 2, 3, 4], size: "all", thr: 40, minDur: 0, hideStale: true };
const S = {
  events: [], animals: new Map(), files: [], raw: [], devices: [], dupes: 0, errors: [],
  ui: "over", tz: "local", act: "series", tbl: "animals", sort: { key: "start", asc: true }, limit: 300,
  f: null, win: null, hl: null, cur: null,
};
const M_DEF = { mode: "device", win: 300, reach: 1, dh: 0, side: false, xwin: 1000, order: [] };
const M = { ...M_DEF };

function loadSettings() {
  const s = store.get("settings", {});
  S.ui = ["over", "time", "table"].includes(s.ui) ? s.ui : "over";
  S.tz = s.tz === "utc" ? "utc" : "local";
  S.act = s.act === "profile" ? "profile" : "series";
  S.tbl = s.tbl === "events" ? "events" : "animals";
  const f = { ...F_DEF, ...(s.f || {}) };
  S.f = { from: f.from, to: f.to, offDevices: new Set(f.offDevices), devices: new Set(), sensors: new Set(f.sensors),
          size: f.size, thr: f.thr, minDur: f.minDur, hideStale: f.hideStale };
  let m = store.get("merge", null);
  if (!m) { try { m = JSON.parse(localStorage.getItem("reptrap-merge") || "null"); } catch (e) { m = null; } }   /* older version */
  Object.assign(M, M_DEF, m || {});
}
function saveSettings() {
  const f = S.f;
  const ok = store.set("settings", {
    ui: S.ui, tz: S.tz, act: S.act, tbl: S.tbl,
    f: { from: f.from, to: f.to, offDevices: [...f.offDevices], sensors: [...f.sensors], size: f.size, thr: f.thr, minDur: f.minDur, hideStale: f.hideStale },
  });
  if (!ok) warnStorage();
}
function saveMerge() { if (!store.set("merge", M)) warnStorage(); }
let storageWarned = false;
function warnStorage() {
  if (storageWarned) return;
  storageWarned = true;
  toast("Der Browser speichert gerade nichts (Speicher voll oder blockiert). Die Auswertung funktioniert trotzdem.", "error");
}

/* ================================================================ parsing and loading */
function parseCSV(text, fname) {
  const lines = text.replace(/\r/g, "").split("\n").filter((l) => l.trim());
  if (!lines.length) throw new Error(fname + ": Die Datei ist leer.");
  const head = lines[0].split(",").map((s) => s.trim());
  const need = ["nr", "animal", "start_utc", "device_s", "sensor", "duration_ms", "min_dist_mm", "height_mm", "stale"];
  const idx = {};
  for (const k of need.concat(["device", "first"])) idx[k] = head.indexOf(k);
  for (const k of need) {
    if (idx[k] < 0) throw new Error(fname + ": Die Spalte „" + k + "“ fehlt. Ist das ein RepTrap-Export (reptrap events export)?");
  }
  const out = [];
  for (let i = 1; i < lines.length; i++) {
    const c = lines[i].split(",");
    if (c.length < head.length) continue;
    const ts = c[idx.start_utc].trim();
    let t = null;
    if (ts) {
      const v = Date.parse(ts.replace(/\.(\d{1,3})Z$/, (m, f) => "." + f.padEnd(3, "0") + "Z"));
      t = isNaN(v) ? null : v;
    }
    const e = {
      device: idx.device >= 0 ? c[idx.device].trim() : "Datei " + fname,
      nr: +c[idx.nr], animal: +c[idx.animal], first: idx.first >= 0 ? c[idx.first].trim() === "1" : null,
      t, dev: c[idx.device_s], sensor: +c[idx.sensor],
      dur: +c[idx.duration_ms] || 0, minDist: +c[idx.min_dist_mm] || 0, height: +c[idx.height_mm] || 0,
      stale: c[idx.stale].trim() === "1",
    };
    if (!e.sensor) continue;
    /* animal 0: the first record of the animal was overwritten -> it stands alone */
    e.devKey = e.device + "|" + (e.animal > 0 ? "a" + e.animal : "u" + e.nr);
    e.ds = parseFloat(c[idx.device_s]) || 0;
    out.push(e);
  }
  if (!out.length) throw new Error(fname + ": Die Datei enthält keine Ereignisse.");
  if (idx.first < 0) {          /* older export: the first event of an animal is the one with the smallest number */
    const min = new Map();
    for (const e of out) if (!(min.get(e.devKey) <= e.nr)) min.set(e.devKey, e.nr);
    for (const e of out) e.first = e.animal <= 0 || min.get(e.devKey) === e.nr;
  }
  return out;
}
const devLabel = (d) => (/^[0-9a-f]{2}(:[0-9a-f]{2}){5}$/i.test(d) ? "…" + d.slice(-5) : d);

async function loadFiles(files, add) {
  const items = [];
  for (const f of files) {
    try { items.push({ name: f.name, text: await f.text() }); } catch (e) { toast(f.name + ": Die Datei lässt sich nicht lesen.", "error"); }
  }
  loadTexts(items, add, add ? "add" : "open");
}
/* how: open | add | restore | embedded */
function loadTexts(items, add, how) {
  const parsed = [];
  S.errors = [];
  for (const it of items) {
    try { parsed.push({ ...it, ev: parseCSV(it.text, it.name) }); } catch (err) { S.errors.push(err.message); toast(err.message, "error"); }
  }
  if (!parsed.length) return false;
  add = add && S.events.length > 0;
  const base = add ? S.events : [];
  const seen = new Set(base.map((e) => e.device + "|" + e.nr + "|" + e.dev));
  let dupes = 0, added = 0;
  const events = base.slice();
  for (const p of parsed) {
    for (const e of p.ev) {
      const k = e.device + "|" + e.nr + "|" + e.dev;
      if (seen.has(k)) { dupes++; continue; }
      seen.add(k); events.push(e); added++;
    }
  }
  S.files = (add ? S.files : []).concat(parsed.map((p) => ({ name: p.name, n: p.ev.length })));
  S.raw = (add ? S.raw : []).concat(parsed.map((p) => ({ name: p.name, text: p.text })));
  S.dupes = (add ? S.dupes : 0) + dupes;
  build(events, how === "restore");
  if (how === "restore") {
    toast("Die Daten vom letzten Mal sind wieder geladen (" + S.files.length + (S.files.length === 1 ? " Datei)." : " Dateien)."), "info");
  } else {
    if (how !== "embedded" && !store.set("files", S.raw)) toast("Die Dateien sind zu groß für den Browser-Speicher. Beim nächsten Öffnen bitte neu laden.", "error");
    toast((parsed.length === 1 ? parsed[0].name : parsed.length + " Dateien") + " geladen: " + nf.format(added) + " Sensor-Ereignisse" +
      (dupes ? ", " + nf.format(dupes) + " doppelte übersprungen" : "") + ".", "success");
  }
  return true;
}

function build(events, keepFilter) {
  S.events = events;
  S.devices = [...new Set(S.events.map((e) => e.device))].sort();
  S.f.devices = new Set(S.devices.filter((d) => !S.f.offDevices.has(d)));
  if (!S.f.devices.size) { S.f.devices = new Set(S.devices); S.f.offDevices.clear(); }
  if (!keepFilter) { S.f.from = S.f.to = null; }
  S.win = null; S.limit = 300;
  saveSettings();
  buildDeviceFilter();
  syncInputs();
  regroup();
  showView(S.ui);
}

/* ================================================================ merging sensor events into animals */
/* Sets e.key (the animal) on every event. */
function assignAnimals(events) {
  if (M.mode !== "calc") { for (const e of events) e.key = e.devKey; return; }
  const par = events.map((_, i) => i);
  const find = (i) => { while (par[i] !== i) { par[i] = par[par[i]]; i = par[i]; } return i; };
  const byDev = new Map();
  events.forEach((e, i) => { if (!byDev.has(e.device)) byDev.set(e.device, []); byDev.get(e.device).push(i); });
  /* 1) within a device, on its own clock (works without time): a new event joins the animal of a nearby
        sensor that saw something at most M.win ms before it started - like the firmware */
  for (const idx of byDev.values()) {
    idx.sort((p, q) => events[p].ds - events[q].ds || events[p].sensor - events[q].sensor);
    let open = [];
    for (const i of idx) {
      const e = events[i], s0 = e.ds * 1000;
      open = open.filter((j) => events[j].ds * 1000 + events[j].dur + M.win >= s0);
      let best = -1;
      if (M.win > 0) {
        for (const j of open) {
          const o = events[j], d = Math.abs(o.sensor - e.sensor);
          if (d < 1 || d > M.reach) continue;
          if (M.dh > 0 && e.height && o.height && Math.abs(e.height - o.height) > M.dh) continue;
          const bd = best < 0 ? 9 : Math.abs(events[best].sensor - e.sensor);
          if (d < bd || (d === bd && o.sensor < events[best].sensor)) best = j;
        }
      }
      if (best >= 0) par[i] = find(best);
      open.push(i);
    }
  }
  /* 2) devices side by side: sensor 4 of one touches sensor 1 of the next (needs the time) */
  if (M.side && M.win > 0) {
    const order = deviceOrder();
    for (let k = 0; k + 1 < order.length; k++) {
      const ea = (byDev.get(order[k]) || []).filter((i) => events[i].sensor === 4 && events[i].t != null);
      const eb = (byDev.get(order[k + 1]) || []).filter((i) => events[i].sensor === 1 && events[i].t != null).sort((p, q) => events[p].t - events[q].t);
      const tol = M.win + M.xwin, maxDur = Math.max(0, ...eb.map((i) => events[i].dur));
      for (const i of ea) {
        const A = events[i];
        let lo = 0, hi = eb.length;
        while (lo < hi) { const m = (lo + hi) >> 1; if (events[eb[m]].t < A.t - tol - maxDur) lo = m + 1; else hi = m; }
        for (let m = lo; m < eb.length && events[eb[m]].t <= A.t + A.dur + tol; m++) {
          const B = events[eb[m]];
          if (B.t + B.dur + tol < A.t) continue;
          if (M.dh > 0 && A.height && B.height && Math.abs(A.height - B.height) > M.dh) continue;
          let ra = find(i), rb = find(eb[m]);
          if (ra === rb) continue;
          if ((events[rb].t ?? Infinity) < (events[ra].t ?? Infinity)) [ra, rb] = [rb, ra];
          par[rb] = ra;                                   /* the earlier start stays the root */
        }
      }
    }
  }
  events.forEach((e, i) => { const r = events[find(i)]; e.key = "m|" + r.device + "|" + r.nr; });
}
function deviceOrder() {
  const o = M.order.filter((d) => S.devices.includes(d));
  for (const d of S.devices) if (!o.includes(d)) o.push(d);
  return o;
}
function groupAnimals(events) {
  const map = new Map();
  for (const e of events) {
    let a = map.get(e.key);
    if (!a) { a = { key: e.key, device: e.device, nr: 0, ev: [], t: null, end: null, maxH: 0, minDist: 1e9, sensors: new Set(), counted: false }; map.set(e.key, a); }
    a.ev.push(e);
    a.maxH = Math.max(a.maxH, e.height);
    a.minDist = Math.min(a.minDist, e.minDist);
    a.sensors.add(e.sensor);
    if (e.t != null) { a.t = a.t == null ? e.t : Math.min(a.t, e.t); a.end = a.end == null ? e.t + e.dur : Math.max(a.end, e.t + e.dur); }
  }
  /* An animal is counted where it starts. It started before the loaded files if all its events continue
     an animal of the device (first = 0) whose first event is not loaded. */
  const loaded = new Set(events.map((e) => e.device + "|" + e.nr));
  const startsHere = (e) => e.first !== false || e.animal <= 0 || loaded.has(e.device + "|" + e.animal);
  for (const a of map.values()) {
    a.counted = a.ev.some(startsHere);
    if (M.mode === "calc") {
      const f = a.ev.reduce((p, e) => ((e.t ?? Infinity) < (p.t ?? Infinity) || (p.t == null && e.t == null && e.ds < p.ds) ? e : p));
      a.nr = f.nr; a.device = f.device;
    } else a.nr = a.ev[0].animal;
    a.devices = new Set(a.ev.map((e) => e.device));
  }
  return map;
}
const countAnimals = (map) => { let n = 0; for (const a of map.values()) if (a.counted) n++; return n; };
function regroup() {
  assignAnimals(S.events);
  S.animals = groupAnimals(S.events);
  S.hl = null;
  let devCount = countAnimals(S.animals);                  /* the device's own grouping, for comparison */
  if (M.mode === "calc") {
    const keep = S.events.map((e) => e.key);
    for (const e of S.events) e.key = e.devKey;
    devCount = countAnimals(groupAnimals(S.events));
    S.events.forEach((e, i) => { e.key = keep[i]; });
  }
  syncMerge(devCount);
  render();
}

/* ================================================================ time helpers */
const pad = (n, w = 2) => String(n).padStart(w, "0");
const tzOff = (t) => (S.tz === "utc" ? 0 : -new Date(t).getTimezoneOffset() * 60000);
function P(t) {
  const d = new Date(t + tzOff(t));
  return { Y: d.getUTCFullYear(), M: d.getUTCMonth() + 1, D: d.getUTCDate(), h: d.getUTCHours(), m: d.getUTCMinutes(), s: d.getUTCSeconds(), ms: d.getUTCMilliseconds() };
}
const fmtDate = (t) => { const p = P(t); return pad(p.D) + "." + pad(p.M) + "." + p.Y; };
function fmtTime(t, sec = true, cs = false) {
  const p = P(t);
  let s = pad(p.h) + ":" + pad(p.m);
  if (sec) s += ":" + pad(p.s);
  if (cs) s += "," + pad(Math.floor(p.ms / 10));
  return s;
}
const fmtDT = (t, cs = false) => (t == null ? "—" : fmtDate(t) + " " + fmtTime(t, true, cs));
const floorTo = (t, step) => { const o = tzOff(t); return Math.floor((t + o) / step) * step - o; };
function toInput(t) { if (t == null) return ""; const p = P(t); return p.Y + "-" + pad(p.M) + "-" + pad(p.D) + "T" + pad(p.h) + ":" + pad(p.m) + ":" + pad(p.s); }
function fromInput(v) {
  if (!v) return null;
  const m = v.match(/^(\d+)-(\d+)-(\d+)T(\d+):(\d+)(?::(\d+))?/);
  if (!m) return null;
  const a = m.slice(1).map((x) => +(x || 0));
  return S.tz === "utc" ? Date.UTC(a[0], a[1] - 1, a[2], a[3], a[4], a[5]) : new Date(a[0], a[1] - 1, a[2], a[3], a[4], a[5]).getTime();
}
function fmtDur(ms) {
  if (ms < 1000) return ms + " ms";
  if (ms < 60000) return (ms / 1000).toFixed(1).replace(".", ",") + " s";
  return Math.floor(ms / 60000) + " min " + Math.round((ms % 60000) / 1000) + " s";
}

/* ================================================================ filtering */
const CLASS_NAME = { small: "klein", large: "groß", unknown: "unbekannt" };
const CLASS_ORDER = ["small", "large", "unknown"];
const CLASS_VAR = { small: "--small", large: "--large", unknown: "--unknown-size" };
const colOf = (cls) => css(CLASS_VAR[cls]);
const classOf = (a) => (a.maxH <= 0 ? "unknown" : a.maxH < S.f.thr ? "small" : "large");
function evPass(e) {
  const f = S.f;
  if (!f.sensors.has(e.sensor) || !f.devices.has(e.device)) return false;
  if (f.hideStale && e.stale) return false;
  if (e.dur < f.minDur) return false;
  if (f.from != null || f.to != null) {
    if (e.t == null) return false;
    if (f.from != null && e.t < f.from) return false;
    if (f.to != null && e.t > f.to) return false;
  }
  return true;
}
/* animals: counted animals that pass; events: all passing events, also of animals that began before the
   loaded files (counted in an earlier export) */
function compute() {
  const animals = [], events = [];
  let carried = 0;
  for (const a of S.animals.values()) {
    const cls = classOf(a);
    if (S.f.size !== "all" && S.f.size !== cls) continue;
    const ev = a.ev.filter(evPass);
    if (!ev.length) continue;
    if (a.counted) animals.push({ a, cls, ev }); else carried++;
    for (const e of ev) events.push(e);
  }
  return { animals, events, carried };
}

/* ================================================================ rendering */
function render() {
  if (!S.events.length) return;
  S.cur = compute();
  renderInfo();
  if (S.ui === "over") { renderTiles(); renderActivity(); renderHist(); renderSensors(); }
  else if (S.ui === "time") renderTimeline();
  else renderTable();
}

function renderInfo() {
  const ts = S.events.filter((e) => e.t != null).map((e) => e.t);
  let s = nf.format(S.cur.animals.length) + " Tiere · " + nf.format(S.cur.events.length) + " von " + nf.format(S.events.length) + " Ereignissen";
  if (ts.length) s += " · " + fmtDate(Math.min(...ts)) + " – " + fmtDate(Math.max(...ts));
  $("fileinfo").textContent = s;
  $("fileinfo").hidden = false;
  $("files").innerHTML = S.files.map((f) => `<div class="f" title="${esc(f.name)}"><span>${esc(f.name)}</span><span>${nf.format(f.n)}</span></div>`).join("") +
    (S.devices.length > 1 ? `<div class="side-note">${S.devices.length} Geräte</div>` : "");
}

function tile(label, value, opts = {}) {
  const d = document.createElement("div");
  d.className = "tile" + (opts.hero ? " hero" : "");
  d.innerHTML = `<div class="k">${opts.key ? `<span class="swatch" style="background:${colOf(opts.key)}"></span>` : ""}${esc(label)}</div>` +
    `<div class="n">${esc(value)}</div>` + (opts.hint ? `<div class="s">${esc(opts.hint)}</div>` : "");
  return d;
}
function renderTiles() {
  const { animals, events } = S.cur;
  const n = { small: 0, large: 0, unknown: 0 };
  for (const x of animals) n[x.cls]++;
  $("tiles").replaceChildren(
    tile("Tiere", nf.format(animals.length), { hero: true, hint: "Nachbarsensoren zusammengefasst" }),
    tile("klein (unter " + S.f.thr + " mm)", nf.format(n.small), { key: "small" }),
    tile("groß (ab " + S.f.thr + " mm)", nf.format(n.large), { key: "large" }),
    tile("Größe unbekannt", nf.format(n.unknown), { key: "unknown", hint: "Sensor sah keinen Boden" }),
    tile("Sensor-Ereignisse", nf.format(events.length)),
  );
  const notes = [];
  const untimed = S.events.filter((e) => e.t == null).length;
  if (untimed) notes.push(nf.format(untimed) + " Ereignisse haben keine Uhrzeit (die Geräteuhr war nicht gestellt). Sie fehlen in Aktivität und Zeitachse" +
    (S.f.from != null || S.f.to != null ? " und werden durch den Zeitraum ausgeblendet." : ", sind aber mitgezählt."));
  const c = S.cur.carried;
  if (c) notes.push((c === 1 ? "1 Tier begann" : nf.format(c) + " Tiere begannen") + " vor den geladenen Dateien und wurde" + (c === 1 ? "" : "n") +
    " im früheren Export gezählt: die Ereignisse sind sichtbar, zählen hier aber nicht als neues Tier.");
  if (S.dupes) notes.push((S.dupes === 1 ? "1 Eintrag war" : nf.format(S.dupes) + " Einträge waren") + " in mehreren Dateien und zähl" + (S.dupes === 1 ? "t" : "en") + " nur einmal.");
  const stale = S.events.filter((e) => e.stale).length;
  if (stale && S.f.hideStale) notes.push(nf.format(stale) + " Ereignisse mit unbewegtem Objekt (wurde zum neuen Hintergrund) sind ausgeblendet.");
  $("notes").hidden = !notes.length;
  $("notes").innerHTML = notes.map((t) => `<div>${esc(t)}</div>`).join("");
}

function legend(el, items) {
  el.innerHTML = items.map(([cls, label]) => `<span><span class="swatch" style="background:${colOf(cls)}"></span>${esc(label)}</span>`).join("");
}

const NS = "http://www.w3.org/2000/svg";
function el(tag, attrs, parent) {
  const e = document.createElementNS(NS, tag);
  for (const k in attrs) e.setAttribute(k, attrs[k]);
  if (parent) parent.append(e);
  return e;
}
function txt(parent, x, y, s, attrs = {}) { const t = el("text", { x, y, ...attrs }, parent); t.textContent = s; return t; }
function niceStep(max, n = 4) {
  if (max <= 0) return 1;
  const raw = max / n, p = Math.pow(10, Math.floor(Math.log10(raw))), f = raw / p;
  return Math.max(1, (f <= 1 ? 1 : f <= 2 ? 2 : f <= 5 ? 5 : 10) * p);
}
/* bar path: 4 px rounded data end, square at the baseline */
function barPath(x, y, w, h, r = 4) {
  r = Math.min(r, w / 2, h);
  return `M${x},${y + h}V${y + r}Q${x},${y} ${x + r},${y}H${x + w - r}Q${x + w},${y} ${x + w},${y + r}V${y + h}Z`;
}
function hbarPath(x, y, w, h, r = 4) {
  r = Math.min(r, h / 2, w);
  return `M${x},${y}H${x + w - r}Q${x + w},${y} ${x + w},${y + r}V${y + h - r}Q${x + w},${y + h} ${x + w - r},${y + h}H${x}Z`;
}
/* tooltip rows: {v: headline} or {t: text, key: class} */
function showTip(ev, rows) {
  ui.tip(rows.map((r) => (r.v != null ? ui.tipHead(r.v)
    : `<div class="t">${r.key ? `<span class="swatch" style="background:${colOf(r.key)}"></span>` : ""}${esc(r.t)}</div>`)).join(""), ev.clientX, ev.clientY);
}
const hideTip = ui.hideTip;
const svgSize = (svg) => [svg.clientWidth || 600, svg.clientHeight || 200];

/* ---------------- activity (stacked columns) */
const STEPS = [60e3, 5 * 60e3, 15 * 60e3, 30 * 60e3, 3600e3, 3 * 3600e3, 6 * 3600e3, 12 * 3600e3, 86400e3, 7 * 86400e3];
const stepName = (s) => (s < 3600e3 ? s / 60e3 + " Minute" + (s > 60e3 ? "n" : "") : s < 86400e3 ? s / 3600e3 + " Stunde" + (s > 3600e3 ? "n" : "") : s === 86400e3 ? "Tag" : "Woche");
function renderActivity() {
  const svg = $("act");
  svg.replaceChildren();
  legend($("act-legend"), CLASS_ORDER.map((c) => [c, CLASS_NAME[c]]));
  const items = S.cur.animals.filter((x) => x.a.t != null).map((x) => ({ t: x.a.t, cls: x.cls }));
  const [W, H] = svgSize(svg), L = 40, R = 8, T = 8, B = 24;
  let bins = [], labelOf, tipOf;
  if (S.act === "profile") {
    bins = Array.from({ length: 24 }, (_, h) => ({ k: h, small: 0, large: 0, unknown: 0 }));
    for (const it of items) bins[P(it.t).h][it.cls]++;
    labelOf = (b) => (b.k % 3 === 0 ? pad(b.k) + " Uhr" : "");
    tipOf = (b) => pad(b.k) + ":00–" + pad(b.k) + ":59 Uhr";
    $("act-sub").textContent = "Tiere je Stunde des Tages, alle Tage zusammen";
  } else {
    if (!items.length) { txt(svg, W / 2, H / 2, "keine Tiere mit Uhrzeit im Filter", { "text-anchor": "middle" }); $("act-sub").textContent = ""; return; }
    const t0 = S.f.from ?? Math.min(...items.map((i) => i.t)), t1 = S.f.to ?? Math.max(...items.map((i) => i.t));
    const span = Math.max(1, t1 - t0);
    const step = STEPS.find((s) => span / s <= 60) || STEPS[STEPS.length - 1];
    const b0 = floorTo(t0, step), nb = Math.floor((floorTo(t1, step) - b0) / step) + 1;
    bins = Array.from({ length: nb }, (_, i) => ({ k: b0 + i * step, small: 0, large: 0, unknown: 0 }));
    for (const it of items) { const i = Math.floor((it.t - b0) / step); if (bins[i]) bins[i][it.cls]++; }
    const every = Math.ceil(nb / Math.max(1, Math.floor((W - L) / 80)));
    let lastDay = "";
    labelOf = (b, i) => {                                  /* the date appears on the first label of each day */
      if (i % every) return "";
      const day = fmtDate(b.k).slice(0, 6);
      if (step >= 86400e3) return day;
      const lab = (day !== lastDay ? day + " " : "") + fmtTime(b.k, false);
      lastDay = day;
      return lab;
    };
    tipOf = (b) => (step >= 86400e3 ? fmtDate(b.k) + (step > 86400e3 ? " – " + fmtDate(b.k + step - 1) : "") : fmtDate(b.k) + " " + fmtTime(b.k, false) + "–" + fmtTime(b.k + step - 1, false));
    $("act-sub").textContent = "Tiere je " + stepName(step) + " (Startzeit des Tiers)";
  }
  const max = Math.max(1, ...bins.map((b) => b.small + b.large + b.unknown));
  const st = niceStep(max), top = Math.ceil(max / st) * st;
  const y = (v) => T + (H - T - B) * (1 - v / top);
  for (let v = 0; v <= top; v += st) {
    if (v > 0) el("line", { x1: L, x2: W - R, y1: y(v), y2: y(v), stroke: "var(--grid)" }, svg);
    txt(svg, L - 6, y(v) + 4, nf.format(v), { "text-anchor": "end" });
  }
  el("line", { x1: L, x2: W - R, y1: y(0), y2: y(0), stroke: "var(--axis)" }, svg);
  const band = (W - L - R) / bins.length, bw = Math.max(2, Math.min(24, band - 2));
  bins.forEach((b, i) => {
    const x = L + i * band + (band - bw) / 2;
    const cg = el("g", {}, svg);
    let acc = 0;
    const present = CLASS_ORDER.filter((c) => b[c] > 0);
    present.forEach((c, j) => {
      const h0 = y(acc), h1 = y(acc + b[c]), gap = j > 0 ? 2 : 0;           /* 2 px surface gap between segments */
      const hh = Math.max(0, h0 - h1 - gap);
      el("path", { d: j === present.length - 1 ? barPath(x, h1, bw, hh) : `M${x},${h1}h${bw}v${hh}h${-bw}Z`, fill: colOf(c) }, cg);
      acc += b[c];
    });
    const lab = labelOf(b, i);
    if (lab) txt(svg, L + i * band + band / 2, H - 6, lab, { "text-anchor": "middle" });
    const hit = el("rect", { x: L + i * band, y: T, width: band, height: H - T - B, fill: "transparent" }, cg);
    hit.addEventListener("pointermove", (ev) => {
      const tot = b.small + b.large + b.unknown;
      showTip(ev, [{ v: nf.format(tot) + " Tiere" }, { t: tipOf(b, i) }, ...CLASS_ORDER.filter((c) => b[c]).map((c) => ({ t: nf.format(b[c]) + " " + CLASS_NAME[c], key: c }))]);
    });
    hit.addEventListener("pointerleave", hideTip);
  });
}

/* ---------------- timeline (canvas, zoom and pan) */
const tl = { lanes: 4, laneH: 30, top: 6, axisH: 24, left: 34, devs: [] };
function lanesSetup(H) {
  tl.devs = S.devices.filter((d) => S.f.devices.has(d));
  tl.lanes = Math.max(1, tl.devs.length) * 4;
  tl.laneH = Math.max(14, Math.min(96, (H - tl.top - tl.axisH) / tl.lanes));
  tl.left = tl.devs.length > 1 ? 74 : 34;
}
const laneOf = (e) => tl.devs.indexOf(e.device) * 4 + e.sensor - 1;
function dataExtent() {
  const ev = S.cur.events.filter((e) => e.t != null);
  if (!ev.length) return null;
  let t0 = Infinity, t1 = -Infinity;
  for (const e of ev) { t0 = Math.min(t0, e.t); t1 = Math.max(t1, e.t + e.dur); }
  const p = Math.max(1000, (t1 - t0) * 0.02);
  return [t0 - p, t1 + p];
}
const TICKS = [1e3, 2e3, 5e3, 10e3, 15e3, 30e3, 60e3, 120e3, 300e3, 600e3, 900e3, 1800e3, 3600e3, 7200e3, 10800e3, 21600e3, 43200e3, 86400e3, 2 * 86400e3, 7 * 86400e3, 30 * 86400e3];
function renderTimeline() {
  legend($("tl-legend"), CLASS_ORDER.map((c) => [c, CLASS_NAME[c]]));
  if (!S.win) S.win = dataExtent();
  drawTimeline();
}
function roundRect(c, x, y, w, h, r) {
  r = Math.min(r, w / 2, h / 2);
  c.beginPath();
  c.moveTo(x + r, y); c.arcTo(x + w, y, x + w, y + h, r); c.arcTo(x + w, y + h, x, y + h, r);
  c.arcTo(x, y + h, x, y, r); c.arcTo(x, y, x + w, y, r); c.closePath(); c.fill();
}
function drawTimeline() {
  const cv = $("tl"), dpr = devicePixelRatio || 1;
  const W = cv.clientWidth, H = cv.clientHeight;
  if (!W || !H) return;
  lanesSetup(H);
  cv.width = W * dpr; cv.height = H * dpr;
  const c = cv.getContext("2d");
  c.setTransform(dpr, 0, 0, dpr, 0, 0);
  c.clearRect(0, 0, W, H);
  c.font = "12px " + (css("--font") || "system-ui");
  const ink2 = css("--text-3"), grid = css("--grid"), axis = css("--axis"), bottom = tl.top + tl.lanes * tl.laneH;
  for (let i = 0; i < tl.lanes; i++) {
    c.fillStyle = ink2; c.textBaseline = "middle"; c.textAlign = "left";
    c.fillText((tl.devs.length > 1 ? devLabel(tl.devs[Math.floor(i / 4)]) + " " : "") + "S" + ((i % 4) + 1), 4, tl.top + i * tl.laneH + tl.laneH / 2);
    c.strokeStyle = i % 4 === 0 && i > 0 ? axis : grid; c.lineWidth = 1;
    if (i > 0) { c.beginPath(); c.moveTo(tl.left, tl.top + i * tl.laneH + 0.5); c.lineTo(W, tl.top + i * tl.laneH + 0.5); c.stroke(); }
  }
  if (!S.win) { c.fillStyle = ink2; c.fillText("keine Ereignisse mit Uhrzeit im Filter", tl.left + 10, tl.top + tl.laneH * 2); return; }
  const [t0, t1] = S.win, plotW = W - tl.left - 6;
  const x = (t) => tl.left + ((t - t0) / (t1 - t0)) * plotW;
  const step = TICKS.find((s) => (s / (t1 - t0)) * plotW >= 110) || TICKS[TICKS.length - 1];
  c.strokeStyle = grid; c.fillStyle = ink2; c.textBaseline = "alphabetic"; c.textAlign = "center";
  let lastDay = "";
  for (let t = floorTo(t0, step) + step; t < t1; t += step) {
    const px = Math.round(x(t)) + 0.5;
    c.beginPath(); c.moveTo(px, tl.top); c.lineTo(px, bottom); c.stroke();
    const day = fmtDate(t).slice(0, 6);
    let lab = step >= 86400e3 ? day : fmtTime(t, step < 60e3);
    if (step < 86400e3 && day !== lastDay) lab = day + " " + lab;
    lastDay = day;
    c.fillText(lab, px, bottom + 18);                     /* the scale sits right under the lanes */
  }
  c.strokeStyle = axis;
  c.beginPath(); c.moveTo(tl.left, bottom + 0.5); c.lineTo(W - 6, bottom + 0.5); c.stroke();
  c.save();
  c.beginPath(); c.rect(tl.left, 0, plotW, H); c.clip();
  const colors = { small: colOf("small"), large: colOf("large"), unknown: colOf("unknown") };
  const hlEv = S.hl ? (S.animals.get(S.hl)?.ev.filter(evPass) || []) : [];
  const padY = Math.min(10, tl.laneH * 0.2);
  for (const e of S.cur.events) {
    if (e.t == null || e.t + e.dur < t0 || e.t > t1) continue;
    const xs = x(e.t), w = Math.max(3, x(e.t + e.dur) - xs);
    c.globalAlpha = S.hl && e.key !== S.hl ? 0.25 : 1;
    c.fillStyle = colors[classOf(S.animals.get(e.key))];
    roundRect(c, xs, tl.top + laneOf(e) * tl.laneH + padY, w, tl.laneH - 2 * padY, 3);
  }
  c.globalAlpha = 1;
  if (hlEv.length > 1) {                                   /* connect the events of the highlighted animal */
    const pts = hlEv.filter((e) => e.t != null).map((e) => [x(e.t) + 1.5, tl.top + laneOf(e) * tl.laneH + tl.laneH / 2]).sort((a, b) => a[1] - b[1]);
    c.strokeStyle = css("--text"); c.lineWidth = 1.5; c.setLineDash([3, 3]);
    c.beginPath(); pts.forEach(([px, py], i) => (i ? c.lineTo(px, py) : c.moveTo(px, py))); c.stroke(); c.setLineDash([]);
  }
  c.restore();
}
function tlHit(ev) {
  if (!S.win) return null;
  const r = $("tl").getBoundingClientRect(), mx = ev.clientX - r.left, my = ev.clientY - r.top;
  const lane = Math.floor((my - tl.top) / tl.laneH);
  if (lane < 0 || lane >= tl.lanes) return null;
  const [t0, t1] = S.win, plotW = r.width - tl.left - 6;
  const x = (t) => tl.left + ((t - t0) / (t1 - t0)) * plotW;
  let best = null, bd = 6;
  for (const e of S.cur.events) {
    if (e.t == null || laneOf(e) !== lane) continue;
    const xs = x(e.t), xe = Math.max(xs + 3, x(e.t + e.dur));
    const d = mx < xs ? xs - mx : mx > xe ? mx - xe : 0;
    if (d < bd) { bd = d; best = e; }
  }
  return best;
}
function eventTip(ev, e) {
  const a = S.animals.get(e.key), cls = classOf(a);
  const others = a.ev.filter((o) => o !== e).map((o) => (o.device !== e.device ? devLabel(o.device) + " " : "") + "S" + o.sensor);
  showTip(ev, [
    { v: "Tier " + (a.nr || "?") + " · " + CLASS_NAME[cls] + (a.maxH ? " · " + a.maxH + " mm hoch" : "") },
    ...(a.counted ? [] : [{ t: "begann vor den geladenen Dateien (dort gezählt)" }]),
    { t: (S.devices.length > 1 ? "Gerät " + devLabel(e.device) + " · " : "") + "Sensor " + e.sensor + " · " + fmtDT(e.t, true) },
    { t: "Höhe " + (e.height ? e.height + " mm" : "unbekannt") + " · Dauer " + fmtDur(e.dur) + (e.stale ? " · unbewegt" : ""), key: cls },
    ...(others.length ? [{ t: "zusammengefasst mit " + others.join(", ") }] : []),
  ]);
}
function setupTimeline() {
  const cv = $("tl");
  let drag = null;
  cv.addEventListener("wheel", (ev) => {
    if (!S.win) return;
    ev.preventDefault();
    const r = cv.getBoundingClientRect(), plotW = r.width - tl.left - 6;
    const [t0, t1] = S.win, f = (ev.clientX - r.left - tl.left) / plotW;
    const tm = t0 + Math.min(1, Math.max(0, f)) * (t1 - t0);
    const span = Math.max(2000, (t1 - t0) * (ev.deltaY > 0 ? 1.25 : 0.8));
    S.win = [tm - (tm - t0) / (t1 - t0) * span, tm + (t1 - tm) / (t1 - t0) * span];
    drawTimeline();
  }, { passive: false });
  cv.addEventListener("pointerdown", (ev) => { if (S.win) { drag = { x: ev.clientX, v: S.win.slice() }; cv.setPointerCapture(ev.pointerId); cv.classList.add("drag"); } });
  cv.addEventListener("pointerup", () => { drag = null; cv.classList.remove("drag"); });
  cv.addEventListener("pointermove", (ev) => {
    if (drag) {
      const plotW = cv.getBoundingClientRect().width - tl.left - 6, dt = ((ev.clientX - drag.x) / plotW) * (drag.v[1] - drag.v[0]);
      S.win = [drag.v[0] - dt, drag.v[1] - dt];
      hideTip(); drawTimeline();
      return;
    }
    const e = tlHit(ev), key = e ? e.key : null;
    if (key !== S.hl) { S.hl = key; drawTimeline(); }
    if (e) eventTip(ev, e); else hideTip();
  });
  cv.addEventListener("pointerleave", () => { hideTip(); if (S.hl) { S.hl = null; drawTimeline(); } });
  cv.addEventListener("dblclick", () => { S.win = dataExtent(); drawTimeline(); });
  $("tl-reset").onclick = () => { S.win = dataExtent(); drawTimeline(); };
  $("tl-take").onclick = () => {
    if (!S.win) return;
    S.f.from = Math.round(S.win[0]); S.f.to = Math.round(S.win[1]);
    saveSettings(); syncInputs(); render();
    toast("Zeitraum auf den Ausschnitt gesetzt: " + fmtDT(S.f.from) + " bis " + fmtDT(S.f.to) + ".", "success");
  };
}

/* ---------------- height histogram */
function renderHist() {
  const svg = $("hist");
  svg.replaceChildren();
  const hs = S.cur.animals.map((x) => x.a.maxH);
  const unk = hs.filter((h) => h <= 0).length, known = hs.filter((h) => h > 0);
  const [W, H] = svgSize(svg), L = 36, R = 10, T = 18, B = 24;
  if (!known.length) { txt(svg, W / 2, H / 2, unk ? unk + " Tiere ohne bekannte Größe" : "keine Tiere im Filter", { "text-anchor": "middle" }); return; }
  const bin = 5, hmax = Math.max(S.f.thr + bin, ...known), nb = Math.ceil(hmax / bin);
  const counts = new Array(nb).fill(0);
  for (const h of known) counts[Math.min(nb - 1, Math.floor((h - 1) / bin))]++;
  const max = Math.max(1, ...counts), st = niceStep(max), top = Math.ceil(max / st) * st;
  const y = (v) => T + (H - T - B) * (1 - v / top), band = (W - L - R) / nb, bw = Math.max(2, Math.min(24, band - 2));
  const xv = (mm) => L + (mm / (nb * bin)) * (W - L - R);
  for (let v = 0; v <= top; v += st) {
    if (v) el("line", { x1: L, x2: W - R, y1: y(v), y2: y(v), stroke: "var(--grid)" }, svg);
    txt(svg, L - 6, y(v) + 4, nf.format(v), { "text-anchor": "end" });
  }
  el("line", { x1: L, x2: W - R, y1: y(0), y2: y(0), stroke: "var(--axis)" }, svg);
  const every = Math.ceil(nb / Math.max(1, Math.floor((W - L) / 45)));
  counts.forEach((n, i) => {
    const lo = i * bin + 1, hi = (i + 1) * bin, cls = hi < S.f.thr ? "small" : lo >= S.f.thr ? "large" : (lo + hi) / 2 < S.f.thr ? "small" : "large";
    const x = L + i * band + (band - bw) / 2;
    const cg = el("g", {}, svg);
    if (n) el("path", { d: barPath(x, y(n), bw, y(0) - y(n)), fill: colOf(cls) }, cg);
    if (i % every === 0) txt(svg, L + i * band, H - 6, i * bin + (i === 0 ? " mm" : ""), { "text-anchor": i === 0 ? "start" : "middle" });
    const hit = el("rect", { x: L + i * band, y: T, width: band, height: H - T - B, fill: "transparent" }, cg);
    hit.addEventListener("pointermove", (ev) => showTip(ev, [{ v: nf.format(n) + " Tiere" }, { t: lo + "–" + hi + " mm · " + CLASS_NAME[cls], key: cls }]));
    hit.addEventListener("pointerleave", hideTip);
  });
  const rx = xv(S.f.thr - 0.5);
  el("line", { x1: rx, x2: rx, y1: T - 6, y2: y(0), stroke: "var(--text-3)", "stroke-width": 1.5, "stroke-dasharray": "6 4" }, svg);
  txt(svg, rx + 4, T - 6, "Grenze " + S.f.thr + " mm", { class: "val" });
  if (unk) txt(svg, W - R, T + 4, unk + " ohne Größe", { "text-anchor": "end" });
}

/* ---------------- per sensor */
function renderSensors() {
  const svg = $("sens");
  svg.replaceChildren();
  const devs = S.devices.filter((d) => S.f.devices.has(d)), multi = devs.length > 1;
  const rows = [];
  for (const d of devs) for (let s = 1; s <= 4; s++) rows.push({ d, s, n: 0 });
  for (const e of S.cur.events) { const r = rows[devs.indexOf(e.device) * 4 + e.sensor - 1]; if (r) r.n++; }
  const [W, H] = svgSize(svg), T = 4;
  const rowH = Math.max(18, Math.min(48, (H - T) / Math.max(1, rows.length))), bh = Math.min(20, rowH * 0.55);
  const L = multi ? 110 : 70, R = 56;
  const max = Math.max(1, ...rows.map((r) => r.n)), tot = rows.reduce((a, r) => a + r.n, 0) || 1;
  rows.forEach((r, i) => {
    const yy = T + i * rowH + (rowH - bh) / 2;
    const rg = el("g", {}, svg);
    txt(rg, 0, yy + bh / 2 + 4, (multi ? devLabel(r.d) + " " : "") + "Sensor " + r.s);
    const w = ((W - L - R) * r.n) / max;
    if (r.n) el("path", { d: hbarPath(L, yy, Math.max(2, w), bh), fill: "var(--data)" }, rg);
    txt(rg, L + w + 6, yy + bh / 2 + 4, nf.format(r.n), { class: "val" });
    const hit = el("rect", { x: 0, y: T + i * rowH, width: W, height: rowH, fill: "transparent" }, rg);
    hit.addEventListener("pointermove", (ev) => showTip(ev, [{ v: nf.format(r.n) + " Ereignisse" },
      { t: (multi ? "Gerät " + r.d + " · " : "") + "Sensor " + r.s + " · " + Math.round((r.n / tot) * 100) + " % aller Ereignisse" }]));
    hit.addEventListener("pointerleave", hideTip);
  });
  el("line", { x1: L + 0.5, x2: L + 0.5, y1: T, y2: T + rows.length * rowH, stroke: "var(--axis)" }, svg);
}

/* ---------------- table */
const span = (ev) => {
  const t = ev.filter((e) => e.t != null);
  if (!t.length) return Math.max(...ev.map((e) => e.dur));
  return Math.max(...t.map((e) => e.t + e.dur)) - Math.min(...t.map((e) => e.t));
};
function sensorList(x) {
  if (x.a.devices.size < 2) return [...new Set(x.ev.map((e) => e.sensor))].sort().join(", ");
  return [...new Set(x.ev.map((e) => devLabel(e.device) + " S" + e.sensor))].sort().join(", ");
}
const COLS = {
  animals: [
    ["nr", "Tier", (x) => x.a.nr || "?", (x) => x.a.nr],
    ["start", "Beginn", (x) => fmtDT(x.a.t, true), (x) => x.a.t ?? Infinity, "l"],
    ["h", "Höhe max.", (x) => (x.a.maxH ? x.a.maxH + " mm" : "—"), (x) => x.a.maxH],
    ["cls", "Größe", (x) => CLASS_NAME[x.cls], (x) => CLASS_ORDER.indexOf(x.cls), "l"],
    ["sensors", "Sensoren", (x) => sensorList(x), (x) => Math.min(...x.ev.map((e) => e.sensor)), "l"],
    ["n", "Ereignisse", (x) => x.ev.length, (x) => x.ev.length],
    ["dur", "Dauer", (x) => fmtDur(span(x.ev)), (x) => span(x.ev)],
  ],
  events: [
    ["nr", "Nr.", (e) => e.nr, (e) => e.nr],
    ["animal", "Tier", (e) => S.animals.get(e.key).nr || "?", (e) => S.animals.get(e.key).nr],
    ["start", "Beginn", (e) => fmtDT(e.t, true), (e) => e.t ?? Infinity, "l"],
    ["sensor", "Sensor", (e) => e.sensor, (e) => e.sensor],
    ["h", "Höhe", (e) => (e.height ? e.height + " mm" : "—"), (e) => e.height],
    ["dur", "Dauer", (e) => fmtDur(e.dur), (e) => e.dur],
    ["stale", "unbewegt", (e) => (e.stale ? "ja" : ""), (e) => +e.stale],
    ["d", "Abstand zum Sensor", (e) => e.minDist + " mm", (e) => e.minDist, "muted"],
  ],
};
const DEV_COL = {
  animals: ["dev", "Gerät", (x) => devLabel(x.a.device), (x) => S.devices.indexOf(x.a.device), "l"],
  events: ["dev", "Gerät", (e) => devLabel(e.device), (e) => S.devices.indexOf(e.device), "l"],
};
function renderTable() {
  const cols = S.devices.length > 1 ? [DEV_COL[S.tbl], ...COLS[S.tbl]] : COLS[S.tbl];
  const rows = S.tbl === "animals" ? S.cur.animals.slice() : S.cur.events.slice();
  const c = cols.find((x) => x[0] === S.sort.key) || cols[1];
  rows.sort((a, b) => (c[3](a) - c[3](b)) * (S.sort.asc ? 1 : -1));
  const tr = document.createElement("tr");
  for (const k of cols) {
    const th = document.createElement("th");
    th.textContent = k[1];
    th.className = "sortable" + (k[4] ? " " + k[4] : "") + (k[0] === c[0] ? " sorted" + (S.sort.asc ? " asc" : "") : "");
    th.title = "nach dieser Spalte sortieren";
    th.onclick = () => { S.sort = { key: k[0], asc: S.sort.key === k[0] ? !S.sort.asc : true }; renderTable(); };
    tr.append(th);
  }
  $("tbl").tHead.replaceChildren(tr);
  const frag = document.createDocumentFragment();
  for (const r of rows.slice(0, S.limit)) {
    const row = document.createElement("tr");
    for (const k of cols) { const td = document.createElement("td"); td.textContent = k[2](r); if (k[4]) td.className = k[4]; row.append(td); }
    frag.append(row);
  }
  $("tbl").tBodies[0].replaceChildren(frag);
  $("tbl-more").hidden = rows.length <= S.limit;
  $("tbl-sub").textContent = nf.format(rows.length) + (S.tbl === "animals" ? " Tiere" : " Sensor-Ereignisse") +
    (rows.length > S.limit ? ", die ersten " + nf.format(S.limit) + " angezeigt" : "") + " · Spaltenkopf klicken zum Sortieren";
}

/* ================================================================ controls */
function fieldError(fieldId, errId, msg) {
  $(fieldId).classList.toggle("invalid", !!msg);
  $(errId).hidden = !msg;
  $(errId).textContent = msg || "";
}
/* number field: applies valid values, shows a clear message otherwise; Enter applies */
function numberField(id, min, max, apply, live) {
  const inp = $(id), fld = "fld-" + id.replace(/^f-/, ""), err = "err-" + id.replace(/^f-/, "");
  const run = () => {
    const raw = inp.value.trim(), v = Number(raw);
    if (raw === "" || !Number.isInteger(v) || v < min || v > max) {
      fieldError(fld, err, max >= 1e6 ? `Ganze Zahl ab ${min}` : `Ganze Zahl ${min}–${max}`);
      return;
    }
    fieldError(fld, err, "");
    apply(v);
  };
  inp.addEventListener(live ? "input" : "change", run);
  inp.addEventListener("keydown", (e) => { if (e.key === "Enter") { e.preventDefault(); run(); inp.select(); } });
}
function syncInputs() {
  $("f-from").value = toInput(S.f.from);
  $("f-to").value = toInput(S.f.to);
  $("f-thr").value = S.f.thr;
  $("f-dur").value = S.f.minDur;
  $("f-size").value = S.f.size;
  $("f-stale").checked = S.f.hideStale;
  $("tz").value = S.tz;
  for (const cb of $("f-sensors").querySelectorAll("input")) cb.checked = S.f.sensors.has(+cb.value);
  for (const id of ["fld-range", "fld-thr", "fld-dur"]) $(id).classList.remove("invalid");
  for (const id of ["err-range", "err-thr", "err-dur"]) $(id).hidden = true;
  $("act-series").setAttribute("aria-pressed", S.act === "series");
  $("act-profile").setAttribute("aria-pressed", S.act === "profile");
  $("tbl-animals").setAttribute("aria-pressed", S.tbl === "animals");
  $("tbl-events").setAttribute("aria-pressed", S.tbl === "events");
}
function buildDeviceFilter() {
  const box = $("f-devices");
  box.replaceChildren();
  $("f-devices-grp").hidden = S.devices.length < 2;
  for (const d of S.devices) {
    const l = document.createElement("label"), cb = document.createElement("input");
    l.className = "check"; l.title = d;
    cb.type = "checkbox"; cb.checked = S.f.devices.has(d);
    cb.onchange = () => {
      if (cb.checked) { S.f.devices.add(d); S.f.offDevices.delete(d); } else { S.f.devices.delete(d); S.f.offDevices.add(d); }
      changed();
    };
    l.append(cb, document.createTextNode(devLabel(d)));
    box.append(l);
  }
}
/* any filter change: save, redraw, start the timeline and table over */
function changed() { S.win = null; S.limit = 300; saveSettings(); render(); }

function syncMerge(devCount) {
  const calc = M.mode === "calc", multi = S.devices.length > 1;
  $("m-mode").value = M.mode;
  $("m-win").value = M.win; $("m-reach").value = String(M.reach); $("m-dh").value = M.dh;
  $("m-side").checked = M.side; $("m-xwin").value = M.xwin;
  for (const id of ["m-win", "m-reach", "m-dh", "m-side"]) $(id).disabled = !calc;
  $("m-xwin").disabled = !calc || !M.side;
  $("m-side-row").hidden = !multi;
  const box = $("m-order");
  box.replaceChildren();
  deviceOrder().forEach((d, k) => {
    if (k) {
      const b = document.createElement("button");
      b.className = "btn btn-sm"; b.textContent = "⇄"; b.title = "Reihenfolge tauschen"; b.disabled = !calc || !M.side;
      b.onclick = () => { const o = deviceOrder(); [o[k - 1], o[k]] = [o[k], o[k - 1]]; M.order = o; saveMerge(); regroup(); toast("Reihenfolge der Geräte getauscht.", "success"); };
      box.append(b);
    }
    const c = document.createElement("span");
    c.className = "chip"; c.title = d; c.textContent = devLabel(d);
    box.append(c);
  });
  const now = countAnimals(S.animals);
  $("m-sum").textContent = !S.events.length ? "" : calc
    ? "Neu berechnet: " + nf.format(now) + " Tiere (Gerät: " + nf.format(devCount) + ")."
    : "Wie vom Gerät: " + nf.format(now) + " Tiere.";
}
function wireMerge() {
  const setM = (k, v) => { M[k] = v; saveMerge(); if (S.events.length) regroup(); else syncMerge(0); };
  $("m-mode").onchange = () => setM("mode", $("m-mode").value);
  numberField("m-win", 0, 10000, (v) => setM("win", v));
  $("m-reach").onchange = () => setM("reach", +$("m-reach").value);
  numberField("m-dh", 0, 255, (v) => setM("dh", v));
  $("m-side").onchange = () => setM("side", $("m-side").checked);
  numberField("m-xwin", 0, 10000, (v) => setM("xwin", v));
}

const VIEWS = {
  over: ["Übersicht", "Wie viele Tiere, wann und wie groß"],
  time: ["Zeitachse", "Jedes Sensor-Ereignis auf der Zeitachse, zum Hineinzoomen"],
  table: ["Tabelle", "Alle Tiere oder Sensor-Ereignisse im Filter"],
};
function showView(name) {
  if (!VIEWS[name]) name = "over";
  S.ui = name;
  const has = S.events.length > 0;
  for (const b of document.querySelectorAll(".nav button")) {
    if (b.dataset.view === name) b.setAttribute("aria-current", "page"); else b.removeAttribute("aria-current");
    b.disabled = !has;
  }
  $("empty").hidden = has;
  for (const v of ["over", "time", "table"]) $("view-" + v).hidden = !has || v !== name;
  $("view-title").textContent = has ? VIEWS[name][0] : "Daten laden";
  $("view-desc").textContent = has ? VIEWS[name][1] : "CSV-Exporte der RepTrap öffnen, um die Zählung auszuwerten";
  $("export").disabled = !has; $("add").disabled = !has;
  hideTip();
  if (has) { saveSettings(); render(); }
}

function setup() {
  for (let i = 1; i <= 4; i++) {
    const l = document.createElement("label"), cb = document.createElement("input");
    l.className = "check";
    cb.type = "checkbox"; cb.value = i;
    cb.onchange = () => { if (cb.checked) S.f.sensors.add(i); else S.f.sensors.delete(i); changed(); };
    l.append(cb, document.createTextNode(String(i)));
    $("f-sensors").append(l);
  }
  const range = () => {
    const from = fromInput($("f-from").value), to = fromInput($("f-to").value);
    if (from != null && to != null && from > to) { fieldError("fld-range", "err-range", "„von“ muss vor „bis“ liegen."); return; }
    fieldError("fld-range", "err-range", "");
    S.f.from = from; S.f.to = to; changed();
  };
  for (const id of ["f-from", "f-to"]) {
    $(id).addEventListener("change", range);
    $(id).addEventListener("keydown", (e) => { if (e.key === "Enter") { e.preventDefault(); range(); } });
  }
  $("f-all").onclick = () => { S.f.from = S.f.to = null; syncInputs(); changed(); toast("Zeitraum aufgehoben, alles wird gezeigt.", "success"); };
  $("f-size").onchange = () => { S.f.size = $("f-size").value; changed(); };
  numberField("f-thr", 1, 255, (v) => { S.f.thr = v; saveSettings(); render(); }, true);
  numberField("f-dur", 0, 1e9, (v) => { S.f.minDur = v; changed(); });
  $("f-stale").onchange = () => { S.f.hideStale = $("f-stale").checked; changed(); };
  $("tz").onchange = () => { S.tz = $("tz").value; syncInputs(); saveSettings(); render(); toast("Uhrzeiten jetzt in " + (S.tz === "utc" ? "UTC." : "lokaler Zeit."), "info"); };
  const seg = (on, off, fn) => { $(on).onclick = () => { $(on).setAttribute("aria-pressed", "true"); $(off).setAttribute("aria-pressed", "false"); fn(); saveSettings(); }; };
  seg("act-series", "act-profile", () => { S.act = "series"; renderActivity(); });
  seg("act-profile", "act-series", () => { S.act = "profile"; renderActivity(); });
  seg("tbl-animals", "tbl-events", () => { S.tbl = "animals"; S.limit = 300; S.sort = { key: "start", asc: true }; renderTable(); });
  seg("tbl-events", "tbl-animals", () => { S.tbl = "events"; S.limit = 300; S.sort = { key: "start", asc: true }; renderTable(); });
  $("tbl-more").onclick = () => { S.limit += 1000; renderTable(); };
  $("export").onclick = exportCSV;
  for (const b of document.querySelectorAll(".nav button")) b.onclick = () => showView(b.dataset.view);
  let addMode = false;
  $("open").onclick = $("open2").onclick = () => { addMode = false; $("file").click(); };
  $("add").onclick = () => { addMode = true; $("file").click(); };
  $("file").onchange = () => { const fs = [...$("file").files]; if (fs.length) loadFiles(fs, addMode); $("file").value = ""; };
  setupTimeline();
  /* drag & drop anywhere: adds to what is loaded; "öffnen" starts over */
  addEventListener("dragover", (ev) => { ev.preventDefault(); $("drop").classList.add("over"); });
  addEventListener("dragleave", (ev) => { if (!ev.relatedTarget) $("drop").classList.remove("over"); });
  addEventListener("drop", (ev) => {
    ev.preventDefault(); $("drop").classList.remove("over");
    const fs = [...ev.dataTransfer.files];
    if (fs.length) loadFiles(fs, S.events.length > 0);
  });
  addEventListener("keydown", (e) => {
    if (e.ctrlKey || e.metaKey || e.altKey || /^(INPUT|SELECT|TEXTAREA)$/.test(e.target.tagName)) return;
    if (["1", "2", "3"].includes(e.key) && S.events.length) showView(["over", "time", "table"][+e.key - 1]);
  });
  let rt;
  addEventListener("resize", () => { clearTimeout(rt); rt = setTimeout(render, 120); });
  matchMedia("(prefers-color-scheme: dark)").addEventListener("change", render);
  ui.confirmButton($("reset"), "Wirklich alles löschen?", resetAll);
}
function resetAll() {
  store.clear();
  try { localStorage.removeItem("reptrap-merge"); } catch (e) { /* blocked */ }
  loadSettings();
  S.events = []; S.animals = new Map(); S.files = []; S.raw = []; S.devices = []; S.dupes = 0; S.win = null;
  $("files").innerHTML = '<span class="side-note">Noch keine Daten geladen.</span>';
  $("fileinfo").hidden = true;
  buildDeviceFilter(); syncInputs(); syncMerge(0);
  showView("over");
  toast("Daten und Einstellungen gelöscht.", "success");
}
function exportCSV() {
  const head = "device,nr,animal,first,start_utc,device_s,sensor,duration_ms,min_dist_mm,height_mm,stale";
  const rows = S.cur.events.slice().sort((a, b) => (a.device < b.device ? -1 : a.device > b.device ? 1 : a.nr - b.nr)).map((e) => {
    const ts = e.t != null ? new Date(e.t).toISOString().slice(0, 22) + "Z" : "";
    return [e.device, e.nr, e.animal, e.first ? 1 : 0, ts, e.dev, e.sensor, e.dur, e.minDist, e.height, e.stale ? 1 : 0].join(",");
  });
  const name = (S.files.length === 1 ? S.files[0].name.replace(/\.csv$/i, "") : "reptrap") + "-gefiltert.csv";
  const a = document.createElement("a");
  a.href = URL.createObjectURL(new Blob([head + "\n" + rows.join("\n") + "\n"], { type: "text/csv" }));
  a.download = name;
  document.body.append(a); a.click(); a.remove();
  setTimeout(() => URL.revokeObjectURL(a.href), 1000);
  toast("Gespeichert: " + name + " (" + nf.format(rows.length) + " Sensor-Ereignisse).", "success");
}

/* ================================================================ start */
loadSettings();
setup();
wireMerge();
syncInputs();
syncMerge(0);
const emb = $("embedded-csv").textContent.trim();
if (emb) loadTexts([{ name: $("embedded-csv").dataset.name || "eingebettete Daten.csv", text: emb }], false, "embedded");
else {
  const saved = store.get("files", null);
  if (!(Array.isArray(saved) && saved.length && loadTexts(saved, false, "restore"))) showView(S.ui);
}
