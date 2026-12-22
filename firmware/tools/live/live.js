/* RepTrap Live: the four distance sensors over USB (Web Serial, Chrome or Edge).
 *
 * Protocol of the firmware command "live" (one line each):
 *   @I,<interval_ms>,<macro_period>,<present_mask>,<pitch_mm>,<fov_deg_x10>
 *   @C,<mode>,<confirm_count>,<series_interval_ms>,<series_max>,<count_gap_ms>,<count_merge_ms>
 *   @B,<sensor>,<kind>,<valid_pct>,<mean_mm>,<sd_x10>,<low_mm>,<margin_mm>,<threshold_mm>
 *   @L,<sensor>,<t_ms>,<dist_mm>,<status>,<sigma_mm>,<signal_kcps>,<ambient_kcps>
 *   @E,<reason>
 * The page sends "." every second as keepalive and any other key to stop.
 *
 * Sections: settings · data · automatic scales · trigger simulation · serial · demo · saved session ·
 *           view: live · view: height & noise · view: simulation · views and keys · main loop
 */
"use strict";
const { $, toast, fmt, css, tipRow, tipHead, sizeCanvas } = ui;
const N = 4;
const store = ui.store("reptrap-live");
const SVGNS = "http://www.w3.org/2000/svg";

/* ================================================================ settings (saved automatically) */
const DEFAULTS = { view: "live", smooth: "5", shift: "0", max: "auto", range: "0", wf: "v", hmax: "auto", mode: "dev", confirm: "dev" };
let set = { ...DEFAULTS, ...store.get("settings", {}) };
const settingEls = [...document.querySelectorAll("[data-setting]")];
function saveSettings() {
  if (!store.set("settings", set)) toast("Die Einstellungen konnten nicht gespeichert werden (Browser-Speicher blockiert).", "error");
}
function syncSettings() {
  for (const e of settingEls) {
    const k = e.dataset.setting;
    if (![...e.options].some((o) => o.value === String(set[k]))) set[k] = DEFAULTS[k];
    e.value = set[k];
  }
  wfLayout();
}
/* history across (one row per sensor) or upright (sensors 1-4 side by side, as on the device) */
function wfLayout() {
  if (set.wf !== "h" && set.wf !== "v") set.wf = DEFAULTS.wf;
  const v = set.wf === "v";
  $("wfh-card").hidden = v;
  $("wfv-card").hidden = !v;
  document.querySelector(".grid-live").classList.toggle("vert", v);
  for (const b of document.querySelectorAll("[data-wf]")) b.setAttribute("aria-pressed", String(b.dataset.wf === set.wf));
}
for (const b of document.querySelectorAll("[data-wf]")) {
  b.addEventListener("click", () => { set.wf = b.dataset.wf; saveSettings(); wfLayout(); });
}
for (const e of settingEls) {
  e.addEventListener("change", () => {
    set[e.dataset.setting] = e.value;
    saveSettings();
    onSetting(e.dataset.setting);
  });
}
function onSetting(k) {
  if (k === "shift" || k === "mode" || k === "confirm") simReplay();
  if (k === "max") autoMax.reset();
  if (k === "hmax") autoH.reset();
  if (k === "wf") wfLayout();
  legendKey = "";
}
const smoothN = () => +set.smooth;
const shift = () => +set.shift;

/* ================================================================ data */
const KIND = { ground: "Boden", open: "offen (kein Boden)", edge: "Grenzbereich", unstable: "unruhig", blocked: "verdeckt", none: "–" };
const KEEP_MS = 60000;                                 /* samples kept: curves, histogram, re-simulation, saving */
const DEF_DEV = { mode: 0, confirm: 1, serInt: 3000, serMax: 20, gap: 1000, merge: 300, known: false };
let pitch = 40, fovX10 = 180, tanHalf = Math.tan(9 * Math.PI / 180);
let S, cfg, dev, clockOff, lastT, sim, savedAt = null;

function setFov(x10) { fovX10 = x10 || 180; tanHalf = Math.tan(fovX10 / 20 * Math.PI / 180); }
function resetData() {
  S = Array.from({ length: N }, () => ({ present: false, base: null, samples: [] }));
  cfg = null; dev = { ...DEF_DEV }; clockOff = null; lastT = null; savedAt = null;
  autoMax.reset(); autoH.reset();
  simReset();
}

/* device time -> page time, so drawing does not follow the USB jitter */
function noteClock(s) {
  const off = s.host - s.t;
  if (clockOff == null || off < clockOff) clockOff = off; else clockOff += (off - clockOff) * 0.002;
}
const running = () => mode === "live" || mode === "demo";
/* "now" in device time; when paused or showing a saved recording the time stands still at the last sample */
const viewNow = () => (running() ? performance.now() - (clockOff || 0) : (lastT ?? 0));

function addSample(i, s) {
  const x = S[i];
  x.samples.push(s);
  if (x.samples.length % 256 === 0) {
    const cut = x.samples.findIndex((q) => q.t >= s.t - KEEP_MS);
    if (cut > 0) x.samples.splice(0, cut);
  }
  if (lastT == null || s.t > lastT) lastT = s.t;
  noteClock(s);
  simFeed(i, s);
}

/* current value of sensor i: mean of the last n valid samples. With smoothing a sensor only counts as
   invalid when at least half of its last n samples were invalid, so single dropouts do not flicker. */
function current(i) {
  const a = S[i].samples, n = smoothN();
  if (!a.length) return null;
  const last = a[a.length - 1], now = viewNow();
  const valid = [];
  for (let k = a.length - 1; k >= 0 && valid.length < n; k--) if (a[k].status === 0) valid.push(a[k]);
  let rate = 0;
  for (let k = a.length - 1; k >= 0 && a[k].t > now - 1000; k--) rate++;
  const d = valid.length ? valid.reduce((acc, s) => acc + s.d, 0) / valid.length : null;
  const recent = a.slice(-n), bad = recent.filter((s) => s.status !== 0);
  const ok = d != null && recent.length - bad.length >= Math.ceil(recent.length / 2);
  return { d, last, ok, st: ok ? 0 : (bad.length ? bad[bad.length - 1].status : last.status), rate, lastValid: valid.length ? valid[0].d : null };
}

function groundOf(i) {
  const b = S[i].base;
  return b && (b.kind === "ground" || b.kind === "edge") && b.mean > 0 ? b.mean : null;
}
/* threshold used on this page: the device's, moved by the setting (positive = higher above the ground) */
function thrOf(i) {
  const b = S[i].base;
  return b && b.thr > 0 ? Math.max(0, b.thr - shift()) : 0;
}
const isDet = (i, s) => { const t = thrOf(i); return t > 0 && s.status === 0 && s.d > 0 && s.d < t; };
const thrText = (i) => { const t = thrOf(i); return t ? t + " mm" + (shift() ? ` (Gerät ${S[i].base.thr})` : "") : "–"; };

/* ================================================================ automatic scales
   They grow at once when something does not fit, and shrink only after 5 s with room to spare, so the
   drawings stay calm. The cards themselves never change size. */
function makeAuto(steps, fallback) {
  return {
    v: null, low: null,
    reset() { this.v = null; this.low = null; },
    update(need, now) {
      const want = steps.find((s) => s >= need) || steps[steps.length - 1];
      if (this.v == null || want > this.v) { this.v = want; this.low = null; }
      else if (want < this.v) { if (this.low == null) this.low = now; else if (now - this.low > 5000) { this.v = want; this.low = null; } }
      else this.low = null;
    },
    get(f) { return this.v || f || fallback; },
  };
}
const autoMax = makeAuto([100, 150, 200, 250, 300, 400, 500, 600, 800, 1000, 1300], 200);
const autoH = makeAuto([20, 50, 100, 200, 300, 500, 1000], 50);
function quantile(sorted, q) { return sorted.length ? sorted[Math.min(sorted.length - 1, Math.floor(q * (sorted.length - 1) + 0.5))] : null; }
let autoAt = -1e9;
function updateAuto(now) {
  if (now - autoAt < 500) return;
  autoAt = now;
  const t0 = viewNow() - 10000;
  let needD = 0, needH = 15;
  for (let i = 0; i < N; i++) {
    if (!S[i].present) continue;
    const g = groundOf(i), thr = thrOf(i), ds = [];
    for (let k = S[i].samples.length - 1; k >= 0 && S[i].samples[k].t >= t0; k--) if (S[i].samples[k].status === 0) ds.push(S[i].samples[k].d);
    ds.sort((p, q) => p - q);
    if (g) needD = Math.max(needD, g);
    else if (ds.length) needD = Math.max(needD, quantile(ds, 0.95));
    if (g) {
      if (thr) needH = Math.max(needH, (g - thr) * 1.6);
      if (ds.length) needH = Math.max(needH, (g - ds[Math.min(ds.length - 1, Math.floor(ds.length * 0.005))]) * 1.15);
    }
  }
  if (needD) autoMax.update(needD * 1.08, now);
  autoH.update(needH, now);
}
const scaleMax = () => (set.max === "auto" ? autoMax.get() : +set.max);
function hRange() { const hMax = set.hmax === "auto" ? autoH.get() : +set.hmax; return { hMax, hMin: -Math.max(10, Math.round(hMax * 0.15)) }; }

/* ================================================================ colour ramp (sequential, one hue)
   far (ground) recedes toward the surface, near stands out; dark mode runs the ramp the other way */
const RAMP = ["#cce3fd", "#b6d5f8", "#9dc8f7", "#84b9f3", "#6aabf1", "#519ced", "#338ced", "#257de0", "#2370cd", "#1b64be", "#1757ac", "#0f4a96", "#0e3d7e"];
const darkMq = matchMedia("(prefers-color-scheme: dark)");
const RAMP_RGB = RAMP.map((h) => [1, 3, 5].map((k) => parseInt(h.slice(k, k + 2), 16)));
function rampColor(t) {
  t = Math.max(0, Math.min(1, t));
  const steps = darkMq.matches ? RAMP_RGB.slice().reverse() : RAMP_RGB;
  const x = t * (steps.length - 1), i = Math.min(steps.length - 2, Math.floor(x)), f = x - i;
  const c = steps[i].map((v, k) => Math.round(v + (steps[i + 1][k] - v) * f));
  return `rgb(${c[0]},${c[1]},${c[2]})`;
}
function colorT(d) {
  const hi = scaleMax(), span = +set.range || hi, lo = Math.max(0, hi - span);
  return 1 - (d - lo) / Math.max(1, hi - lo);
}

/* ================================================================ trigger simulation (same rules as main/app.c)
   Photo: a sample below the threshold, then confirm_count more samples of that sensor below it -> photo.
   Then a series: every series_interval_ms a presence check (any sensor below its threshold within one
   measuring period + 69 ms) -> another photo, up to series_max; nothing seen -> armed again.
   Counting: every sensor on its own. A confirmed detection starts an event, every further sample below
   the threshold keeps it alive, count_gap_ms without one ends it. A neighbour that saw something within
   count_merge_ms -> same animal. Not simulated: stale objects / re-baseline after minutes. */
function simParams() {
  return {
    mode: set.mode === "dev" ? dev.mode : +set.mode, confirm: set.confirm === "dev" ? dev.confirm : +set.confirm,
    serInt: dev.serInt, serMax: dev.serMax, gap: dev.gap, merge: dev.merge, win: Math.min(1500, (cfg ? cfg.im : 100) + 69),
  };
}
function simReset() {
  sim = { P: simParams(), ser: { state: 0 }, pend: [null, null, null, null], tr: [null, null, null, null], nextGroup: 1,
          log: [], ev: [], n: { photo: 0, series: 0, reject: 0, events: 0, animals: 0 }, since: null };
}
/* new parameters: compute again over the samples that are still kept */
function simReplay() {
  simReset();
  const all = [];
  for (let i = 0; i < N; i++) for (const s of S[i].samples) all.push([i, s]);
  all.sort((a, b) => a[1].t - b[1].t);
  for (const [i, s] of all) simFeed(i, s);
}
function simLog(e) { sim.log.push(e); if (sim.log.length > 300) sim.log.shift(); }
function simFinish(i) {
  const t = sim.tr[i];
  t.active = false; sim.tr[i] = null;
  sim.n.events++;
  simLog({ kind: "event", sensor: i, t: t.start, tr: t });
}
function simHit(i, t, d) {
  const P = sim.P;
  let tr = sim.tr[i];
  if (!tr) {
    let group = 0;
    for (const j of [i - 1, i + 1]) {
      const n = sim.tr[j];
      if (P.merge > 0 && n && t - n.last <= P.merge) { group = n.group; break; }
    }
    const first = !group;
    if (first) { group = sim.nextGroup++; sim.n.animals++; }
    tr = sim.tr[i] = { active: true, sensor: i, group, first, start: t, last: t, minD: d, maxH: 0 };
    sim.ev.push(tr);
    if (sim.ev.length > 400) sim.ev.shift();
  }
  tr.last = t; tr.minD = Math.min(tr.minD, d);
  const g = groundOf(i);
  if (g && g > d) tr.maxH = Math.max(tr.maxH, g - d);
}
function simAccept(i, s0, s) {
  const P = sim.P;
  if (P.mode !== 1 && !sim.ser.state) {
    sim.ser = { state: 1, count: 1, next: s.t + P.serInt };
    sim.n.photo++;
    simLog({ kind: "photo", sensor: i, t: s.t, d: s0.d, conf: Math.round(s.t - s0.t) });
  }
  if (P.mode !== 0) simHit(i, s.t, s0.d);
}
function simFeed(i, s) {
  const P = sim.P, photos = P.mode !== 1, counting = P.mode !== 0;
  if (sim.since == null) sim.since = s.t;
  for (let j = 0; j < N; j++) if (sim.tr[j] && s.t - sim.tr[j].last >= P.gap) simFinish(j);
  const det = isDet(i, s), sr = sim.ser;
  if (photos && sr.state && s.t >= sr.next) {
    if (s.t > sr.next + P.win) { sim.ser = { state: 0 }; simLog({ kind: "clear", t: sr.next + P.win, n: sr.count }); }
    else if (det) {
      sr.next = s.t + P.serInt;
      if (sr.state === 1 && sr.count < P.serMax) {
        sr.count++; sim.n.photo++; sim.n.series++;
        simLog({ kind: "series", sensor: i, t: s.t, d: s.d, k: sr.count });
      } else if (sr.state === 1) { sr.state = 2; simLog({ kind: "full", t: s.t, n: sr.count }); }
    }
  }
  const p = sim.pend[i];
  if (p) {
    if (det) { if (--p.need <= 0) { sim.pend[i] = null; simAccept(i, p.s0, s); } }
    else {
      sim.pend[i] = null; sim.n.reject++;
      simLog({ kind: "reject", sensor: i, t: s.t, d: p.s0.d, d2: s.d, st: s.status });
    }
    return;
  }
  if (!det) return;
  if (counting && sim.tr[i]) { simHit(i, s.t, s.d); return; }
  if (!(photos && !sim.ser.state) && !counting) return;
  if (P.confirm > 0) sim.pend[i] = { need: P.confirm, s0: s }; else simAccept(i, s, s);
}

/* ================================================================ serial */
const enc = new TextEncoder();
let port = null, reader = null, writer = null, keepTimer = null, demoTimer = null;
let mode = "off", demoPaused = false;                  /* off | wait | live | paused | demo | saved */
let tail = "", promptSeen = false, gotHeader = false;

const MODE_TXT = ["Foto", "Zählen", "Foto und Zählen"];
const dateTxt = (ms) => new Date(ms).toLocaleString("de-DE", { day: "2-digit", month: "2-digit", year: "numeric", hour: "2-digit", minute: "2-digit" });

function setState(m, text, sub) {
  mode = m;
  $("state").textContent = text;
  $("state-sub").textContent = sub || "";
  $("dot").className = "dot" + (m === "live" || m === "demo" ? " on" : m === "wait" ? " wait" : "");
  const connected = !!port;
  $("connect").textContent = connected ? "Trennen" : "Gerät verbinden";
  $("connect").classList.toggle("btn-primary", !connected);
  $("pause").disabled = !((connected && (m === "live" || m === "paused")) || m === "demo" || demoPaused);
  $("pause").textContent = m === "live" || m === "demo" ? "Pause" : "Weiter";
  $("demo").disabled = connected;
  $("demo").textContent = m === "demo" || demoPaused ? "Demo beenden" : "Demo";
  const src = $("source");
  src.hidden = m === "off";
  src.textContent = m === "demo" || demoPaused ? "Demo · simulierte Werte" : m === "saved" ? "Aufnahme vom " + dateTxt(savedAt) : m === "paused" ? "pausiert" : m === "wait" ? "verbinde …" : "Gerät live";
  updateDevInfo();
}
function updateDevInfo() {
  $("devinfo").textContent = cfg
    ? `Gerät: Intervall ${cfg.im} ms, Makroperiode ${cfg.macro}` + (dev.known ? `, Modus ${MODE_TXT[dev.mode] || dev.mode}, Bestätigung ${dev.confirm}` : "")
    : "";
}

async function send(str) { if (writer) await writer.write(enc.encode(str)); }
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function waitFor(cond, ms) {
  const t0 = performance.now();
  while (!cond() && performance.now() - t0 < ms) await sleep(30);
  return cond();
}

function onLine(l) {
  if (!l.startsWith("@")) return;
  const f = l.split(",");
  if (f[0] === "@L" && f.length >= 8) {
    const i = +f[1] - 1;
    if (i >= 0 && i < N) addSample(i, { t: +f[2], d: +f[3], status: +f[4], sigma: +f[5], signal: +f[6], ambient: +f[7], host: performance.now() });
  } else if (f[0] === "@I" && f.length >= 6) {
    resetData();
    cfg = { im: +f[1], macro: +f[2], mask: +f[3] };
    pitch = +f[4] || 40;
    setFov(+f[5]);
    for (let i = 0; i < N; i++) S[i].present = !!(cfg.mask & (1 << i));
    sim.P = simParams();
    gotHeader = true;
    clearInterval(keepTimer);
    keepTimer = setInterval(() => send(".").catch(() => {}), 1000);
    setState("live", "live", "Das Gerät sendet Messwerte.");
  } else if (f[0] === "@C" && f.length >= 7) {
    dev = { mode: +f[1], confirm: +f[2], serInt: +f[3], serMax: +f[4], gap: +f[5], merge: +f[6], known: true };
    simReset();
    updateDevInfo();
  } else if (f[0] === "@B" && f.length >= 9) {
    const i = +f[1] - 1;
    if (i >= 0 && i < N) S[i].base = { kind: f[2], valid: +f[3], mean: +f[4], sd: +f[5] / 10, low: +f[6], margin: +f[7], thr: +f[8] };
  } else if (f[0] === "@E") {
    clearInterval(keepTimer);
    const why = { stopped: "angehalten", timeout: "nach 10 Minuten automatisch beendet", "no keepalive": "Verbindung unterbrochen",
                  "no sensor": "kein Sensor gefunden" }[f[1]] || f[1];
    const saved = saveSession(true);
    setState("paused", "pausiert", "Das Gerät erkennt wieder normal (" + why + ").");
    toast("Pausiert: " + why + ". Das Gerät erkennt wieder." + (saved ? " Messwerte gespeichert." : ""), f[1] === "stopped" ? "success" : "info");
  }
}

async function readLoop() {
  const dec = new TextDecoder();
  let buf = "";
  try {
    while (port && port.readable) {
      reader = port.readable.getReader();
      try {
        for (;;) {
          const { value, done } = await reader.read();
          if (done) break;
          const txt = dec.decode(value, { stream: true });
          tail = (tail + txt).slice(-300);
          if (tail.includes("reptrap>")) { promptSeen = true; tail = ""; }
          buf += txt;
          let k;
          while ((k = buf.indexOf("\n")) >= 0) { onLine(buf.slice(0, k).replace(/\r$/, "")); buf = buf.slice(k + 1); }
          if (buf.length > 4096) buf = "";
        }
      } finally { reader.releaseLock(); reader = null; }
    }
  } catch (e) {
    if (port) { toast("Verbindung verloren: " + e.message, "error"); await closePort(); }
  }
}

async function startLive() {
  setState("wait", "verbinde …", "Warte auf das Gerät (nach einem Neustart bis zu 30 s).");
  promptSeen = false; gotHeader = false;
  for (let k = 0; k < 30 && !promptSeen; k++) {          /* the device may be booting (up to ~10 s) */
    await send("\r");
    await waitFor(() => promptSeen, 1000);
    if (!port) return;
  }
  if (!promptSeen) {
    setState("paused", "keine Antwort", "Läuft die RepTrap-Firmware, und ist das Gerät eingeschaltet?");
    toast("Das Gerät antwortet nicht. Ist es eingeschaltet und läuft die RepTrap-Firmware?", "error");
    return;
  }
  await send("live\r");
  if (await waitFor(() => gotHeader, 4000)) toast("Verbunden. Die Messwerte laufen.", "success");
  else {
    setState("paused", "Befehl fehlt", "Die Firmware kennt den Befehl „live“ nicht.");
    toast("Das Gerät kennt den Befehl „live“ nicht. Bitte die aktuelle Firmware flashen.", "error");
  }
}
async function stopLive() {
  clearInterval(keepTimer);
  if (mode === "live") { await send("q"); await waitFor(() => mode !== "live", 1500); }
}

async function connect() {
  if (!("serial" in navigator)) { $("nosupport").hidden = false; toast("Dieser Browser unterstützt kein Web Serial. Bitte Chrome oder Edge nutzen.", "error"); return; }
  stopDemo(true);
  try {
    port = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x303a }] });
  } catch (e) { port = null; toast("Kein Gerät ausgewählt.", "info"); return; }
  try {
    await port.open({ baudRate: 115200, bufferSize: 65536 });
  } catch (e) {
    port = null;
    toast("Der Anschluss ist belegt. Bitte reptrap, idf.py monitor oder ein Terminal auf diesem Port schließen.", "error");
    return;
  }
  /* RTS with DTR low resets the ESP32-S3: release RTS first, then DTR */
  try { await port.setSignals({ requestToSend: false }); await port.setSignals({ dataTerminalReady: false }); } catch (e) { /* not supported */ }
  writer = port.writable.getWriter();
  readLoop();
  await startLive();
}
async function closePort() {
  clearInterval(keepTimer);
  if (mode === "live") saveSession(true);
  const p = port; port = null;
  try { if (reader) await reader.cancel(); } catch (e) { /* closed */ }
  try { if (writer) { writer.releaseLock(); writer = null; } } catch (e) { /* closed */ }
  try { if (p) await p.close(); } catch (e) { /* closed */ }
  if (lastT != null && cfg && !cfg.demo) { savedAt = savedAt || Date.now(); setState("saved", "getrennt", "Die letzten Messwerte bleiben sichtbar."); }
  else setState("off", "nicht verbunden", "Gerät per USB anschließen und verbinden.");
}
async function disconnect() {
  try { await stopLive(); } catch (e) { /* gone */ }
  await closePort();
  toast("Getrennt. Das Gerät erkennt wieder normal.", "success");
}

$("connect").onclick = () => (port ? disconnect() : connect());
$("pause").onclick = async () => {
  if (mode === "demo") { stopDemo(); demoPaused = true; setState("paused", "Demo pausiert", "Weiter setzt die Demo fort."); toast("Demo pausiert.", "info"); return; }
  if (demoPaused && !port) { startDemo(); return; }
  if (mode === "live") await stopLive(); else if (port) await startLive();
};
if ("serial" in navigator) {
  navigator.serial.addEventListener("disconnect", (e) => { if (e.target === port) { toast("Das Gerät wurde abgezogen.", "error"); closePort(); } });
} else {
  $("nosupport").hidden = false;
  $("connect").disabled = true;
}
addEventListener("pagehide", () => { if (mode === "live") { saveSession(false); send("q").catch(() => {}); } });

/* ================================================================ demo */
function startDemo() {
  demoPaused = false;
  resetData();
  cfg = { im: 12, macro: 50, mask: 15, demo: true };
  dev = { mode: 2, confirm: 1, serInt: 3000, serMax: 20, gap: 1000, merge: 300, known: true };
  sim.P = simParams();
  const ground = [192, 189, 194, 190];
  for (let i = 0; i < N; i++) {
    S[i].present = true;
    S[i].base = { kind: "ground", valid: 100, mean: ground[i], sd: 2.9, low: ground[i] - 4, margin: 6, thr: ground[i] - 10 };
  }
  const t0 = performance.now();
  clearInterval(demoTimer);
  demoTimer = setInterval(() => {
    const now = performance.now(), t = now - t0;
    /* an animal of 30 x 30 mm, 28 mm high, crosses the row in 4 s, then 6 s nothing */
    const ph = (t % 10000) / 4000, ax = ph <= 1 ? -130 + 260 * ph : 1e9, ah = 28, ar = 15;
    for (let i = 0; i < N; i++) {
      const cx = (i - 1.5) * pitch, g = ground[i];
      const rAt = (g - ah) * tanHalf;                    /* spot radius at the height of the animal */
      const cover = Math.max(0, Math.min(1, (rAt + ar - Math.abs(ax - cx)) / (2 * ar)));
      const noise = () => (Math.random() + Math.random() + Math.random() - 1.5) * 4;
      let d = g + noise(), st = 0;
      if (cover > 0.15) d = g - ah * Math.min(1, cover * 1.3) + noise();
      else if (Math.random() < 0.0003) d = g - 14;       /* single outlier, the confirmation drops it */
      if (Math.random() < 0.01) st = 2;
      addSample(i, { t, d: Math.round(d), status: st, sigma: 3, signal: 1800 - Math.round(d * 2), ambient: 15, host: now });
    }
  }, 12);
  setState("demo", "Demo", "Simulierte Werte, kein Gerät nötig.");
  toast("Demo gestartet: ein simuliertes Tier läuft alle 10 s durch.", "success");
}
function stopDemo(quiet) { clearInterval(demoTimer); demoTimer = null; if (quiet) demoPaused = false; }
$("demo").onclick = () => {
  if (mode === "demo" || demoPaused) {
    stopDemo(true); resetData();
    if (!restoreSession()) setState("off", "nicht verbunden", "Gerät per USB anschließen und verbinden.");
    toast("Demo beendet.", "info");
  } else startDemo();
};

/* ================================================================ saved session: the last real recording survives a reload */
function saveSession(withToast) {
  if (!cfg || cfg.demo || lastT == null) return false;
  savedAt = Date.now();
  const data = {
    v: 1, savedAt, cfg, dev, pitch, fovX10, present: S.map((x) => x.present), base: S.map((x) => x.base),
    samples: S.map((x) => x.samples.map((s) => [Math.round(s.t), s.d, s.status, s.sigma, s.signal, s.ambient])),
  };
  if (store.set("session", data)) return true;
  if (withToast) toast("Die Messwerte sind zu groß für den Browser-Speicher und wurden nicht gespeichert.", "error");
  return false;
}
function restoreSession() {
  const d = store.get("session", null);
  if (!d || d.v !== 1 || !d.cfg) return false;
  resetData();
  cfg = d.cfg; dev = d.dev || { ...DEF_DEV }; pitch = d.pitch || 40; setFov(d.fovX10);
  for (let i = 0; i < N; i++) { S[i].present = !!d.present[i]; S[i].base = d.base[i]; }
  sim.P = simParams();
  const all = [];
  for (let i = 0; i < N; i++) for (const a of d.samples[i] || []) all.push([i, { t: a[0], d: a[1], status: a[2], sigma: a[3], signal: a[4], ambient: a[5], host: a[0] }]);
  all.sort((a, b) => a[1].t - b[1].t);
  mode = "saved";                                        /* keeps the time still while replaying */
  for (const [i, s] of all) addSample(i, s);
  savedAt = d.savedAt;
  setState("saved", "gespeicherte Aufnahme", "Die letzten 60 s vom " + dateTxt(savedAt) + ". Verbinden startet neu.");
  return true;
}

/* ================================================================ view: live */
function svgEl(tag, attrs, parent) {
  const e = document.createElementNS(SVGNS, tag);
  for (const k in attrs) e.setAttribute(k, attrs[k]);
  if (parent) parent.appendChild(e);
  return e;
}
function setA(e, attrs) { for (const k in attrs) e.setAttribute(k, attrs[k]); }
/* hatch pattern for invalid measurements (texture, not colour alone) */
function addHatch(svg, id) {
  const defs = svgEl("defs", {}, svg);
  const p = svgEl("pattern", { id, width: 7, height: 7, patternUnits: "userSpaceOnUse", patternTransform: "rotate(45)" }, defs);
  svgEl("rect", { width: 7, height: 7, fill: "var(--surface-2)" }, p);
  svgEl("line", { x1: 0, y1: 0, x2: 0, y2: 7, stroke: "var(--unknown)", "stroke-width": 2 }, p);
}
const STYLE = {
  ground: { fill: "none", stroke: "var(--text-3)", "stroke-width": 1.5, "stroke-dasharray": "6 4" },
  thr: { stroke: "var(--text-3)", "stroke-width": 1, "stroke-dasharray": "2 3" },
  ring: { fill: "none", stroke: "var(--text)", "stroke-width": 2.5 },
  pcb: { fill: "var(--surface-2)", stroke: "var(--border-strong)", "stroke-width": 1 },
};
const topSvg = $("top"), sideSvg = $("side");
addHatch(topSvg, "hatchT"); addHatch(sideSvg, "hatchS");
const T = [], SD = [];
const topBack = svgEl("g", {}, topSvg), topSpots = svgEl("g", {}, topSvg), topFront = svgEl("g", {}, topSvg);
const sideGrid = svgEl("g", {}, sideSvg), sideCones = svgEl("g", {}, sideSvg), sideFront = svgEl("g", {}, sideSvg);
const pcbTop = svgEl("rect", { ...STYLE.pcb, rx: 6 }, topBack);
const pcbSide = svgEl("rect", { ...STYLE.pcb, rx: 3 }, sideFront);
for (let i = 0; i < N; i++) {
  T.push({
    ground: svgEl("circle", STYLE.ground, topBack),
    spot: svgEl("circle", { stroke: "var(--surface)", "stroke-width": 2 }, topSpots),
    ring: svgEl("circle", STYLE.ring, topFront),
    chip: svgEl("rect", { fill: "var(--text-3)", width: 8, height: 8, rx: 1.5 }, topFront),
    num: svgEl("text", { "text-anchor": "middle", class: "big" }, topFront),
    val: svgEl("text", { "text-anchor": "middle", class: "val" }, topFront),
    sub: svgEl("text", { "text-anchor": "middle" }, topFront),
    hit: svgEl("circle", { fill: "transparent" }, topFront),
  });
  SD.push({
    cone: svgEl("polygon", { "stroke-width": 1.5, "stroke-linejoin": "round" }, sideCones),
    ground: svgEl("line", STYLE.ground, sideFront),
    thr: svgEl("line", STYLE.thr, sideFront),
    obj: svgEl("line", { "stroke-width": 2.5, "stroke-linecap": "round", stroke: "var(--text)" }, sideFront),
    lbl: svgEl("text", { "text-anchor": "middle", class: "val" }, sideFront),
    chip: svgEl("rect", { fill: "var(--text-3)", width: 8, height: 6, rx: 1.5 }, sideFront),
    num: svgEl("text", { "text-anchor": "middle" }, sideFront),
    hit: svgEl("polygon", { fill: "transparent" }, sideFront),
  });
  bindHover(T[i].hit, "sensor", i); bindHover(SD[i].hit, "sensor", i);
}
const T_hint = svgEl("text", {}, topBack);
const scaleBar = svgEl("line", { stroke: "var(--text-3)", "stroke-width": 1.5 }, topBack);
const scaleTxt = svgEl("text", {}, topBack);

const worldW = (maxD) => 3 * pitch + 2 * maxD * tanHalf + 24;
const hScale = (W, maxD) => Math.min((W - 64) / worldW(maxD), 9);   /* px per mm */

function drawTop(cur) {
  const W = topSvg.clientWidth, H = topSvg.clientHeight;
  if (!W || !H) return;
  const maxD = scaleMax(), R = maxD * tanHalf, LBL = 68;
  const s = Math.max(0.1, Math.min(hScale(W, maxD), (H - 28 - LBL) / (2 * R)));
  const cx0 = W / 2, cy = 26 + R * s;
  setA(pcbTop, { x: cx0 - (1.5 * pitch + 22) * s, y: cy - 14, width: (3 * pitch + 44) * s, height: 28 });
  const order = [...Array(N).keys()].sort((a, b) => ((cur[b] && cur[b].d) || 0) - ((cur[a] && cur[a].d) || 0));
  order.forEach((i) => topSpots.appendChild(T[i].spot));   /* far (large) first, near (small) on top */
  for (let i = 0; i < N; i++) {
    const t = T[i], x = cx0 + (i - 1.5) * pitch * s, c = cur[i], g = groundOf(i), thr = thrOf(i);
    setA(t.chip, { x: x - 4, y: cy - 4 });
    setA(t.num, { x, y: cy + R * s + 24 });
    t.num.textContent = "Sensor " + (i + 1);
    const vy = cy + R * s + 42;
    setA(t.val, { x, y: vy }); setA(t.sub, { x, y: vy + 16 });
    if (g) setA(t.ground, { cx: x, cy, r: Math.max(1, Math.min(g, maxD * 1.05) * tanHalf * s), visibility: "visible" });
    else setA(t.ground, { visibility: "hidden" });
    if (!S[i].present || !c) {
      setA(t.spot, { visibility: "hidden" }); setA(t.ring, { visibility: "hidden" }); setA(t.hit, { r: 0 });
      t.val.textContent = S[i].present ? "keine Daten" : (cfg ? "fehlt" : "–");
      t.sub.textContent = "";
      continue;
    }
    const d = c.ok && c.d != null ? c.d : (c.lastValid != null ? c.lastValid : (g || maxD));
    const r = Math.max(2, Math.min(d, maxD * 1.05) * tanHalf * s);
    setA(t.spot, { cx: x, cy, r, visibility: "visible", fill: c.ok ? rampColor(colorT(d)) : "url(#hatchT)", "fill-opacity": c.ok ? 0.8 : 1 });
    const below = c.ok && thr > 0 && c.d < thr;
    setA(t.ring, { cx: x, cy, r: r + 3, visibility: below ? "visible" : "hidden" });
    setA(t.hit, { cx: x, cy, r: Math.max(r, 18) });
    t.val.textContent = c.ok ? `${Math.round(c.d)} mm` : `ungültig (${c.st})`;
    const h = g && c.ok ? g - c.d : null;
    t.sub.textContent = below ? `▼ ${Math.round(h)} mm hoch`
      : h != null && h >= 3 ? `${Math.round(h)} mm hoch`
      : h != null && h <= -10 ? "tiefer als Boden" : (g && c.ok ? "Boden" : "");
  }
  const bl = 20 * s;
  setA(scaleBar, { x1: 4, y1: 10, x2: 4 + bl, y2: 10 });
  setA(scaleTxt, { x: 10 + bl, y: 14 }); scaleTxt.textContent = "20 mm";
  T_hint.textContent = "wie auf der Platine, " + pitch + " mm Abstand" + (set.max === "auto" ? " · Skala bis " + maxD + " mm (auto)" : "");
  /* next to the scale bar if there is room, otherwise on its own line below it */
  const roomy = 10 + bl + 48 + T_hint.getComputedTextLength() < W - 4;
  setA(T_hint, { x: W - 4, y: roomy ? 14 : 30, "text-anchor": "end" });
}

let sideTicks = "";
function drawSide(cur) {
  const W = sideSvg.clientWidth, H = sideSvg.clientHeight;
  if (!W || !H) return;
  const maxD = scaleMax(), s = hScale(W, maxD);
  const top0 = 30, sy = (H - top0 - 16) / (maxD * 1.04), cx0 = (W + 48) / 2;
  const step = maxD > 600 ? 200 : maxD > 300 ? 100 : 50, key = W + "|" + H + "|" + maxD;
  if (key !== sideTicks) {                               /* grid every 50 / 100 / 200 mm */
    sideTicks = key;
    sideGrid.replaceChildren();
    for (let v = step; v <= maxD * 1.04; v += step) {
      const y = top0 + v * sy;
      svgEl("line", { stroke: "var(--grid)", x1: 48, x2: W, y1: y, y2: y }, sideGrid);
      svgEl("text", { x: 42, y: y + 4, "text-anchor": "end" }, sideGrid).textContent = v + " mm";
    }
    svgEl("text", { x: 42, y: top0 + 4, "text-anchor": "end" }, sideGrid).textContent = "0";
  }
  setA(pcbSide, { x: cx0 - (1.5 * pitch + 22) * s, y: top0 - 10, width: (3 * pitch + 44) * s, height: 10 });
  for (let i = 0; i < N; i++) {
    const q = SD[i], x = cx0 + (i - 1.5) * pitch * s, c = cur[i], g = groundOf(i), thr = thrOf(i);
    setA(q.chip, { x: x - 4, y: top0 - 2 });
    setA(q.num, { x, y: top0 - 16 }); q.num.textContent = i + 1;
    if (g) { const gy = top0 + Math.min(g, maxD * 1.04) * sy, gw = g * tanHalf * s; setA(q.ground, { x1: x - gw, x2: x + gw, y1: gy, y2: gy, visibility: "visible" }); }
    else setA(q.ground, { visibility: "hidden" });
    if (thr > 0 && g) { const ty = top0 + Math.min(thr, maxD * 1.04) * sy, tw = thr * tanHalf * s; setA(q.thr, { x1: x - tw, x2: x + tw, y1: ty, y2: ty, visibility: "visible" }); }
    else setA(q.thr, { visibility: "hidden" });
    if (!S[i].present || !c) {
      for (const e of [q.cone, q.obj, q.lbl]) setA(e, { visibility: "hidden" });
      setA(q.hit, { points: "" });
      continue;
    }
    const d = Math.min(c.ok && c.d != null ? c.d : (c.lastValid != null ? c.lastValid : (g || maxD)), maxD * 1.04);
    const w = d * tanHalf * s, y = top0 + d * sy;
    const col = c.ok ? rampColor(colorT(d)) : "var(--unknown)";
    setA(q.cone, { points: `${x},${top0} ${x - w},${y} ${x + w},${y}`, visibility: "visible", fill: c.ok ? col : "url(#hatchS)", "fill-opacity": c.ok ? 0.42 : 1, stroke: col });
    const h = g && c.ok ? g - c.d : null;
    setA(q.obj, { x1: x - w, x2: x + w, y1: y, y2: y, visibility: c.ok && (g ? h >= 3 : true) ? "visible" : "hidden" });
    setA(q.hit, { points: `${x},${top0} ${x - Math.max(w, 14)},${y + 4} ${x + Math.max(w, 14)},${y + 4}` });
    if (h != null && h >= 3) { setA(q.lbl, { x, y: y - 7, visibility: "visible" }); q.lbl.textContent = Math.round(h) + " mm hoch"; }
    else if (!c.ok) { setA(q.lbl, { x, y: y - 7, visibility: "visible" }); q.lbl.textContent = "ungültig"; }
    else setA(q.lbl, { visibility: "hidden" });
  }
}

/* history: drawn from the kept samples, so it also works after a pause or for a saved recording */
const wf = $("wf"), wfv = $("wfv");
function drawWf(C) {
  const up = set.wf === "v", cv = up ? wfv : wf;
  if (!sizeCanvas(cv)) return;
  const c = cv.getContext("2d"), W = cv.width, H = cv.height, now = viewNow(), t0 = now - 10000, dpr = devicePixelRatio || 1;
  c.clearRect(0, 0, W, H);
  /* time axis: across from -10 s (left) to now (right), or upright with now at the top */
  const len = up ? H : W, lane = (up ? W : H) / N, cap = 400 * dpr;
  const P = up ? (t) => (now - t) / 10000 * len : (t) => (t - t0) / 10000 * len;
  for (let i = 0; i < N; i++) {
    const a = S[i].samples;
    let k = a.length;
    while (k > 0 && a[k - 1].t >= t0) k--;
    for (; k < a.length; k++) {
      const s = a[k], p0 = P(s.t), p1 = k + 1 < a.length ? P(a[k + 1].t) : P(now);
      const size = Math.max(dpr, Math.min(Math.abs(p1 - p0), cap));
      c.fillStyle = s.status === 0 ? rampColor(colorT(s.d)) : C.unknown;
      if (up) c.fillRect(i * lane + dpr, p0 - size, lane - 2 * dpr, size);
      else c.fillRect(p0, i * lane + dpr, size, lane - 2 * dpr);
    }
  }
}

let legendKey = "";
function drawLegend() {
  const hi = scaleMax(), span = +set.range || hi, lo = Math.max(0, hi - span);
  const key = hi + "|" + lo + "|" + darkMq.matches;
  if (key === legendKey) return;
  legendKey = key;
  const stops = Array.from({ length: 11 }, (_, k) => `${rampColor(1 - k / 10)} ${k * 10}%`).join(",");
  const sym = (inner, w = 20) => `<svg width="${w}" height="14">${inner}</svg>`;
  $("legend").innerHTML =
    `<span>nah <span style="display:inline-block;width:160px;height:10px;border-radius:3px;background:linear-gradient(90deg,${stops})"></span> fern</span>` +
    `<span class="num">${lo} … ${hi} mm${lo > 0 ? " (näher: dunkelste Farbe)" : ""}${set.max === "auto" ? " · automatisch" : ""}</span>` +
    `<span>${sym('<circle cx="10" cy="7" r="6" fill="none" stroke="var(--text-3)" stroke-width="1.5" stroke-dasharray="4 3"/>')} Boden aus der Kalibrierung</span>` +
    `<span>${sym('<circle cx="10" cy="7" r="5.5" fill="none" stroke="var(--text)" stroke-width="2.5"/>')} unter der Auslöseschwelle</span>` +
    `<span>${sym('<circle cx="10" cy="7" r="6" fill="url(#hatchT)" stroke="var(--unknown)"/>')} ungültige Messung</span>`;
}

let tableAt = -1e9;
function drawTable(cur, now) {
  if (now - tableAt < 125) return;                       /* 8 times per second, so the numbers stay readable */
  tableAt = now;
  const rows = [];
  for (let i = 0; i < N; i++) {
    const c = cur[i], b = S[i].base, g = groundOf(i);
    if (!S[i].present) { rows.push(`<tr><td>${i + 1}</td><td class="muted" colspan="9">${cfg ? "nicht vorhanden" : "–"}</td></tr>`); continue; }
    const h = c && c.ok && g ? Math.round(g - c.d) : null;
    rows.push(`<tr><td>${i + 1}</td>` +
      `<td>${c && c.d != null ? Math.round(c.d) + " mm" : "–"}</td>` +
      `<td>${h != null ? h + " mm" : "–"}</td>` +
      `<td${c && !c.ok ? "" : ' class="muted"'}>${c ? (c.ok ? "gültig" : "ungültig (" + c.st + ")") : "–"}</td>` +
      `<td>${c ? c.last.sigma + " mm" : "–"}</td><td>${c ? c.last.signal + " kcps" : "–"}</td><td>${c ? c.last.ambient + " kcps" : "–"}</td>` +
      `<td>${b ? (g ? g + " mm ± " + fmt(b.sd, 1) + ", " : "") + (KIND[b.kind] || b.kind) : "–"}</td>` +
      `<td>${b ? thrText(i) : "–"}</td><td>${c ? c.rate + " /s" : "–"}</td></tr>`);
  }
  $("tbody").innerHTML = rows.join("");
  $("cfginfo").textContent = cfg ? `Intervall ${cfg.im} ms, Makroperiode ${cfg.macro}${cfg.demo ? " (Demo)" : ""}` : "";
}

function sensorTip(cur) {
  const i = hover.i, c = cur[i], b = S[i].base, g = groundOf(i);
  ui.tip(tipHead(`Sensor ${i + 1}: ${c && c.d != null ? Math.round(c.d) + " mm" : "–"}`) +
    (c ? tipRow("Status", c.ok ? "gültig" : "ungültig (" + c.st + ")") + tipRow("Sigma", c.last.sigma + " mm") +
      tipRow("Signal", c.last.signal + " kcps") + tipRow("Umgebungslicht", c.last.ambient + " kcps") : "") +
    (g && c && c.ok ? tipRow("Höhe über Boden", Math.round(g - c.d) + " mm") : "") +
    (b ? tipRow("Boden", g ? g + " mm" : KIND[b.kind] || b.kind) + tipRow("Schwelle", thrText(i)) : "") +
    (c && c.d != null ? tipRow("Messfleck", "Ø " + Math.round(2 * c.d * tanHalf) + " mm") : ""), hover.x, hover.y);
}

/* ================================================================ view: height & noise */
const H_WIN = 10000, HIST_WIN = 30000, PAD_T = 22, PAD_B = 10, LEFT = 56;
const OBJ_RUN = 4, OBJ_PAD = 10;      /* this many samples in a row above the threshold = an object, not noise */
const HR = [];
for (let i = 0; i < N; i++) {
  const r = document.createElement("div");
  r.className = "hrow";
  r.innerHTML = `<canvas class="chart" aria-label="Höhe über Boden, Sensor ${i + 1}"></canvas>` +
    `<canvas class="chart" aria-label="Häufigkeit der Höhe, Sensor ${i + 1}"></canvas><div class="stats"></div>`;
  $("hrows").appendChild(r);
  const [cv, hv] = r.querySelectorAll("canvas");
  HR.push({ cv, hv, cx: cv.getContext("2d"), hx: hv.getContext("2d"), stats: r.querySelector(".stats"), statsAt: -1e9 });
  bindHover(cv, "curve", i);
}
function yOfH(h, H, rg) { const c = Math.max(rg.hMin, Math.min(rg.hMax, h)); return PAD_T + (rg.hMax - c) / (rg.hMax - rg.hMin) * (H - PAD_T - PAD_B); }
function tickStep(hMax) { return hMax <= 20 ? 5 : hMax <= 50 ? 10 : hMax <= 100 ? 25 : hMax <= 200 ? 50 : hMax <= 500 ? 100 : 250; }

function drawHeights(now, C) {
  const rg = hRange(), n = smoothN(), vn = viewNow(), dpr = devicePixelRatio || 1;
  const font = `${12 * dpr}px ${C.font}`;
  for (let i = 0; i < N; i++) {
    const R = HR[i], x = S[i], g = groundOf(i), thr = thrOf(i);
    if (!sizeCanvas(R.cv) || !sizeCanvas(R.hv)) continue;
    const c = R.cx, W = R.cv.width, H = R.cv.height, L = LEFT * dpr;
    const Y = (h) => yOfH(h, H / dpr, rg) * dpr;
    c.clearRect(0, 0, W, H);
    c.font = font; c.textBaseline = "middle"; c.lineWidth = dpr;
    const step = tickStep(rg.hMax);
    for (let v = Math.ceil(rg.hMin / step) * step; v <= rg.hMax; v += step) {
      c.strokeStyle = v === 0 ? C.axis : C.grid;
      c.beginPath(); c.moveTo(L, Y(v)); c.lineTo(W, Y(v)); c.stroke();
      c.fillStyle = C.text3; c.textAlign = "right"; c.fillText(String(v).replace("-", "−") + " mm", L - 6 * dpr, Y(v));
    }
    c.textAlign = "left"; c.fillStyle = C.text; c.font = `600 ${13 * dpr}px ${C.font}`;
    c.fillText("Sensor " + (i + 1), L + 4 * dpr, 9 * dpr);
    c.font = font;
    const hc = R.hx, HW = R.hv.width, HH = R.hv.height;
    hc.clearRect(0, 0, HW, HH);
    if (!x.present || !g) {
      c.fillStyle = C.text3;
      c.fillText(!x.present ? (cfg ? "nicht vorhanden" : "keine Daten") : "kein Boden kalibriert, keine Höhe", L + 80 * dpr, 9 * dpr);
      if (now - R.statsAt > 250) { R.statsAt = now; R.stats.innerHTML = ""; }
      continue;
    }
    const thrH = thr > 0 ? g - thr : null;
    if (thrH != null) {
      c.save(); c.setLineDash([2 * dpr, 3 * dpr]); c.strokeStyle = C.text3;
      c.beginPath(); c.moveTo(L, Y(thrH)); c.lineTo(W, Y(thrH)); c.stroke(); c.restore();
      c.fillStyle = C.text3; c.textAlign = "right";
      c.fillText(`Schwelle ${thrH} mm`, W - 4 * dpr, Y(thrH) - 8 * dpr);
    }
    /* curves: every sample thin, smoothed thick */
    const X = (t) => L + (t - (vn - H_WIN)) / H_WIN * (W - L);
    const a = x.samples;
    let k0 = a.length;
    while (k0 > 0 && a[k0 - 1].t >= vn - H_WIN - 200) k0--;
    c.save(); c.beginPath(); c.rect(L, 0, W - L, H); c.clip();
    c.lineJoin = "round";
    c.strokeStyle = C.data; c.globalAlpha = n > 1 ? 0.35 : 1; c.lineWidth = (n > 1 ? 1 : 1.5) * dpr;
    c.beginPath();
    let pen = false;
    for (let k = k0; k < a.length; k++) {
      const s = a[k];
      if (s.status !== 0) { pen = false; continue; }
      if (pen) c.lineTo(X(s.t), Y(g - s.d)); else c.moveTo(X(s.t), Y(g - s.d));
      pen = true;
    }
    c.stroke(); c.globalAlpha = 1;
    if (n > 1) {
      c.lineWidth = 2 * dpr; c.beginPath();
      const q = []; let sum = 0; pen = false;
      for (let k = Math.max(0, k0 - 3 * n); k < a.length; k++) {
        const s = a[k];
        if (s.status !== 0) continue;
        q.push(s.d); sum += s.d;
        if (q.length > n) sum -= q.shift();
        if (k < k0) continue;
        if (pen) c.lineTo(X(s.t), Y(g - sum / q.length)); else c.moveTo(X(s.t), Y(g - sum / q.length));
        pen = true;
      }
      c.stroke();
    }
    c.fillStyle = C.unknown;                             /* invalid samples: ticks at the bottom */
    for (let k = k0; k < a.length; k++) if (a[k].status !== 0) c.fillRect(X(a[k].t) - dpr, H - 7 * dpr, 2 * dpr, 7 * dpr);
    if (hover && hover.kind === "curve" && hover.i === i) {
      const hx = (hover.x - R.cv.getBoundingClientRect().left) * dpr;
      if (hx >= L) { c.strokeStyle = C.text3; c.lineWidth = dpr; c.beginPath(); c.moveTo(hx, 0); c.lineTo(hx, H); c.stroke(); }
    }
    c.restore();

    /* histogram of the last 30 s on the same height axis; the numbers leave objects out */
    const bin = rg.hMax <= 50 ? 1 : rg.hMax <= 100 ? 2 : rg.hMax <= 200 ? 5 : 10;
    const counts = new Map(), heights = [];
    let total = 0, invalid = 0, over = 0, objMs = 0, h0i = a.length;
    while (h0i > 0 && a[h0i - 1].t >= vn - HIST_WIN) h0i--;
    const obj = new Uint8Array(a.length - h0i);
    for (let k = h0i, run = 0; k <= a.length; k++) {
      if (k < a.length && thr > 0 && a[k].status === 0 && a[k].d < thr) { run++; continue; }
      if (run >= OBJ_RUN) {
        for (let j = Math.max(h0i, k - run - OBJ_PAD); j < Math.min(a.length, k + OBJ_PAD); j++) obj[j - h0i] = 1;
        objMs += a[k - 1].t - a[k - run].t;
      }
      run = 0;
    }
    for (let k = h0i; k < a.length; k++) {
      const s = a[k];
      if (s.status === 0) { const b = Math.floor((g - s.d) / bin); counts.set(b, (counts.get(b) || 0) + 1); }
      if (obj[k - h0i]) continue;
      total++;
      if (s.status !== 0) { invalid++; continue; }
      heights.push(g - s.d);
      if (thr > 0 && s.d < thr) over++;
    }
    let maxC = 0;
    for (const v of counts.values()) maxC = Math.max(maxC, v);
    const YH = (h) => yOfH(h, HH / dpr, rg) * dpr;
    hc.strokeStyle = C.axis; hc.lineWidth = dpr;
    hc.beginPath(); hc.moveTo(0, YH(0)); hc.lineTo(HW, YH(0)); hc.stroke();
    for (const [b, v] of counts) {
      const lo = b * bin;
      if (lo + bin <= rg.hMin || lo >= rg.hMax) continue;
      const y0 = YH(lo + bin), y1 = YH(lo);
      hc.fillStyle = thrH != null && lo + bin > thrH ? C.text : C.data;
      hc.fillRect(0, y0 + 0.5 * dpr, Math.max(dpr, (HW - 4 * dpr) * v / maxC), Math.max(dpr, y1 - y0 - dpr));
    }
    if (thrH != null) {
      hc.save(); hc.setLineDash([2 * dpr, 3 * dpr]); hc.strokeStyle = C.text3;
      hc.beginPath(); hc.moveTo(0, YH(thrH)); hc.lineTo(HW, YH(thrH)); hc.stroke(); hc.restore();
    }
    if (now - R.statsAt > 250) {
      R.statsAt = now;
      heights.sort((p, q) => p - q);
      const mean = heights.length ? heights.reduce((p, q) => p + q, 0) / heights.length : 0;
      const sd = heights.length ? Math.sqrt(heights.reduce((p, q) => p + (q - mean) * (q - mean), 0) / heights.length) : 0;
      const p99 = quantile(heights, 0.99), hiH = heights.length ? heights[heights.length - 1] : null;
      const reserve = thrH != null && p99 != null ? thrH - p99 : null;
      const pct = (v) => (total ? fmt(100 * v / total, v && 100 * v / total < 1 ? 1 : 0) + " %" : "–");
      R.stats.innerHTML = heights.length < 20 ? "<div>zu wenige gültige Messungen</div>" :
        tipRow("Rauschen (Standardabw.)", fmt(sd, 1) + " mm") +
        tipRow("99 % der Werte unter", fmt(p99, 0) + " mm") +
        tipRow("höchster Wert", fmt(hiH, 0) + " mm") +
        tipRow("Schwelle", thrH != null ? thrH + " mm hoch" : "keine") +
        tipRow("einzeln über der Schwelle", over + " (" + pct(over) + ")") +
        tipRow("ungültig", pct(invalid)) +
        (objMs > 0 ? `<div>ohne ${fmt(objMs / 1000, 1)} s mit Objekt</div>` : "") +
        (reserve == null ? "" : reserve > 0
          ? `<div class="ok">✓ ${fmt(reserve, 0)} mm Luft bis zur Schwelle</div>`
          : `<div class="warn">⚠ Rauschen reicht bis an die Schwelle</div>`);
    }
  }
}
function curveTip() {
  const i = hover.i, R = HR[i], g = groundOf(i), a = S[i].samples, rect = R.cv.getBoundingClientRect(), vn = viewNow();
  if (!g || !a.length || hover.x - rect.left < LEFT) { ui.hideTip(); return; }
  const t = vn - H_WIN + (hover.x - rect.left - LEFT) / (rect.width - LEFT) * H_WIN;
  let best = null;
  for (let k = a.length - 1; k >= 0 && a[k].t >= t - 200; k--) if (!best || Math.abs(a[k].t - t) < Math.abs(best.t - t)) best = a[k];
  if (!best) { ui.hideTip(); return; }
  ui.tip(tipHead(`Sensor ${i + 1}: ${best.status === 0 ? (g - best.d) + " mm hoch" : "ungültig"}`) +
    tipRow("Zeit", "vor " + fmt(Math.max(0, vn - best.t) / 1000, 1) + " s") + tipRow("Abstand", best.d + " mm") +
    tipRow("Status", best.status === 0 ? "gültig" : "ungültig (" + best.status + ")") + tipRow("Sigma", best.sigma + " mm") +
    tipRow("Signal", best.signal + " kcps") + tipRow("Schwelle", thrOf(i) ? (g - thrOf(i)) + " mm hoch" : "–"), hover.x, hover.y);
}

/* ================================================================ view: trigger simulation */
const SIM_WIN = 30000, SIM_L = 72;
const sc = $("sc"), scx = sc.getContext("2d");
let simHits = [];
bindHover(sc, "sim", 0);
const relT = (t) => "vor " + fmt(Math.max(0, viewNow() - t) / 1000, 1) + " s";
function drawSim(C) {
  if (!sizeCanvas(sc)) return;
  const P = sim.P, dpr = devicePixelRatio || 1, W = sc.width, H = sc.height, L = SIM_L * dpr, vn = viewNow();
  const X = (t) => L + (t - (vn - SIM_WIN)) / SIM_WIN * (W - L);
  const camH = 32 * dpr, laneH = (H - camH - 8 * dpr) / N, laneY = (i) => camH + 8 * dpr + i * laneH;
  scx.clearRect(0, 0, W, H);
  scx.font = `${12 * dpr}px ${C.font}`; scx.textBaseline = "middle"; scx.textAlign = "left";
  simHits = [];
  scx.fillStyle = C.text3; scx.fillText("Kamera", 0, camH / 2);
  scx.strokeStyle = C.grid; scx.lineWidth = dpr;
  for (let i = 0; i < N; i++) {
    scx.fillStyle = C.text3; scx.fillText("Sensor " + (i + 1), 0, laneY(i) + laneH / 2);
    scx.beginPath(); scx.moveTo(L, laneY(i)); scx.lineTo(W, laneY(i)); scx.stroke();
  }
  for (let k = 1; k < 3; k++) { const gx = X(vn - k * 10000); scx.beginPath(); scx.moveTo(gx, 0); scx.lineTo(gx, H); scx.stroke(); }
  scx.save(); scx.beginPath(); scx.rect(L, 0, W - L, H); scx.clip();
  const light = rampColor(0.22), strong = rampColor(0.85);
  scx.fillStyle = light;                                 /* every sample below the threshold */
  for (let i = 0; i < N; i++) {
    const a = S[i].samples, y = laneY(i) + 4 * dpr, h = laneH - 8 * dpr;
    let run = null, prev = null;
    for (const s of a) {
      if (s.t < vn - SIM_WIN - 1000) continue;
      const det = isDet(i, s);
      if (det && run == null) run = s.t;
      if (!det && run != null) { scx.fillRect(X(run), y, Math.max(dpr, X(s.t) - X(run)), h); run = null; }
      prev = s.t;
    }
    if (run != null) scx.fillRect(X(run), y, Math.max(dpr, X(prev) - X(run)), h);
  }
  if (P.mode !== 0) {                                    /* counting events */
    for (const e of sim.ev) {
      if (e.last < vn - SIM_WIN) continue;
      const y = laneY(e.sensor) + laneH * 0.32, h = laneH * 0.36, x0 = X(e.start), x1 = Math.max(x0 + 3 * dpr, X(e.last));
      scx.fillStyle = strong; scx.fillRect(x0, y, x1 - x0, h);
      if (e.first || x1 - x0 > 40 * dpr) { scx.fillStyle = C.text; scx.fillText("Tier " + e.group, x0 + 2 * dpr, y - 7 * dpr); }
      simHits.push({ x0: x0 / dpr, x1: x1 / dpr, y0: (y - 14 * dpr) / dpr, y1: (y + h) / dpr, html: () => eventTip(e) });
    }
  }
  for (const e of sim.log) {                             /* photos and rejected detections */
    if (e.t < vn - SIM_WIN) continue;
    const px = X(e.t);
    if (e.kind === "photo" || e.kind === "series") {
      scx.strokeStyle = C.text3; scx.lineWidth = dpr; scx.setLineDash([2 * dpr, 3 * dpr]);
      scx.beginPath(); scx.moveTo(px, camH / 2 + 7 * dpr); scx.lineTo(px, laneY(e.sensor) + laneH / 2); scx.stroke(); scx.setLineDash([]);
      scx.beginPath(); scx.arc(px, camH / 2, 6 * dpr, 0, 2 * Math.PI);
      if (e.kind === "photo") { scx.fillStyle = C.text; scx.fill(); }
      else { scx.fillStyle = C.surface; scx.fill(); scx.strokeStyle = C.text; scx.lineWidth = 2 * dpr; scx.stroke(); }
      simHits.push({ x0: px / dpr - 9, x1: px / dpr + 9, y0: 0, y1: camH / dpr, html: () => logTip(e) });
    } else if (e.kind === "reject") {
      const y = laneY(e.sensor) + laneH / 2, r = 5 * dpr;
      scx.strokeStyle = C.text; scx.lineWidth = 2 * dpr;
      scx.beginPath(); scx.moveTo(px - r, y - r); scx.lineTo(px + r, y + r); scx.moveTo(px + r, y - r); scx.lineTo(px - r, y + r); scx.stroke();
      simHits.push({ x0: px / dpr - 9, x1: px / dpr + 9, y0: (y - 10 * dpr) / dpr, y1: (y + 10 * dpr) / dpr, html: () => logTip(e) });
    }
  }
  scx.restore();
}
function eventTip(e) {
  return tipHead(`Ereignis Sensor ${e.sensor + 1}${e.active ? " (läuft)" : ""}`) + tipRow("Beginn", relT(e.start)) +
    tipRow("Dauer", fmt(e.last - e.start, 0) + " ms") + tipRow("kürzester Abstand", e.minD + " mm") +
    tipRow("höchster Punkt", e.maxH ? Math.round(e.maxH) + " mm" : "–") + tipRow("Tier", e.group + (e.first ? " (neu)" : " (wie Nachbar)"));
}
function logTip(e) {
  if (e.kind === "photo") return tipHead(`Foto (Sensor ${e.sensor + 1})`) + tipRow("Zeit", relT(e.t)) + tipRow("Abstand", e.d + " mm") + tipRow("bestätigt nach", e.conf + " ms");
  if (e.kind === "series") return tipHead(`Serienfoto ${e.k} (Sensor ${e.sensor + 1})`) + tipRow("Zeit", relT(e.t)) + tipRow("Abstand", e.d + " mm");
  return tipHead(`Verworfen (Sensor ${e.sensor + 1})`) + tipRow("Zeit", relT(e.t)) + tipRow("erste Messung", e.d + " mm") +
    tipRow("Bestätigung", e.st ? "ungültig (" + e.st + ")" : e.d2 + " mm, nicht unter der Schwelle");
}
function simTipAt() {
  const rect = sc.getBoundingClientRect(), x = hover.x - rect.left, y = hover.y - rect.top;
  const h = simHits.slice().reverse().find((q) => x >= q.x0 && x <= q.x1 && y >= q.y0 && y <= q.y1);
  if (h) ui.tip(h.html(), hover.x, hover.y); else ui.hideTip();
}
let simTextAt = -1e9;
function drawSimText(now) {
  if (now - simTextAt < 250) return;
  simTextAt = now;
  const P = sim.P, n = sim.n, running = sim.tr.filter(Boolean).length;
  $("k-photo").textContent = n.photo;
  $("k-photo-s").textContent = P.mode === 1 ? "Modus Zählen: keine Fotos" : `davon ${n.series} als Serie (alle ${fmt(P.serInt / 1000, 1)} s, höchstens ${P.serMax})`;
  $("k-reject").textContent = n.reject;
  $("k-events").textContent = n.events + running;
  $("k-events-s").textContent = P.mode === 0 ? "Modus Foto: keine Zählung" : `endet ${fmt(P.gap / 1000, 1)} s nach der letzten Messung unter der Schwelle` + (running ? ` · ${running} läuft` : "");
  $("k-animals").textContent = n.animals;
  const since = sim.since != null ? " · seit " + fmt(Math.max(0, viewNow() - sim.since) / 1000, 0) + " s" : "";
  $("siminfo").textContent = `Modus ${MODE_TXT[P.mode]}, Bestätigung ${P.confirm ? P.confirm + " Messung" + (P.confirm > 1 ? "en" : "") : "keine"}` +
    (shift() ? `, Schwelle ${shift() > 0 ? shift() + " mm höher" : -shift() + " mm tiefer"}` : "") +
    (dev.known ? "" : " · Einstellungen des Geräts unbekannt (ältere Firmware), Standardwerte") + since;
  const rows = [];
  for (const e of sim.log.slice(-60).sort((p, q) => q.t - p.t).slice(0, 40)) {
    let what, det;
    if (e.kind === "photo") { what = "Foto"; det = `${e.d} mm, bestätigt nach ${e.conf} ms`; }
    else if (e.kind === "series") { what = "Serienfoto " + e.k; det = `${e.d} mm`; }
    else if (e.kind === "full") { what = "Serie voll"; det = `${e.n} Fotos, Pause bis der Bereich frei ist`; }
    else if (e.kind === "clear") { what = "Serie beendet"; det = `Bereich frei, ${e.n} Foto${e.n > 1 ? "s" : ""}`; }
    else if (e.kind === "reject") { what = "Verworfen"; det = `${e.d} mm, Bestätigung ${e.st ? "ungültig" : e.d2 + " mm"}`; }
    else { const t = e.tr; what = "Ereignis"; det = `${fmt(t.last - t.start, 0)} ms, ${t.maxH ? Math.round(t.maxH) + " mm hoch, " : ""}Tier ${t.group}${t.first ? " (neu)" : " (wie Nachbar)"}`; }
    rows.push(`<tr><td class="l">${relT(e.t)}</td><td class="l">${what}</td><td>${e.sensor != null ? e.sensor + 1 : ""}</td><td class="l">${det}</td></tr>`);
  }
  $("simlog").innerHTML = rows.join("") || '<tr><td class="l muted" colspan="4">noch nichts</td></tr>';
}
let simLegendKey = "";
function drawSimLegend() {
  const key = String(darkMq.matches);
  if (key === simLegendKey) return;
  simLegendKey = key;
  $("simlegend").innerHTML =
    `<span><span class="swatch" style="background:${rampColor(0.22)}"></span> unter der Schwelle (jede Messung)</span>` +
    `<span><span class="swatch" style="background:${rampColor(0.85)}"></span> Ereignis (Zählung)</span>` +
    `<span><svg width="14" height="14"><circle cx="7" cy="7" r="5.5" fill="var(--text)"/></svg> Foto</span>` +
    `<span><svg width="14" height="14"><circle cx="7" cy="7" r="5" fill="var(--surface)" stroke="var(--text)" stroke-width="2"/></svg> Serienfoto</span>` +
    `<span><svg width="14" height="14"><path d="M3 3 L11 11 M11 3 L3 11" stroke="var(--text)" stroke-width="2"/></svg> verworfen</span>`;
}
$("sim-reset").onclick = () => { simReset(); toast("Zähler neu gestartet. Gezählt wird ab jetzt.", "success"); };

/* ================================================================ views, hover, keys, reset */
const VIEWS = {
  live: ["Live", "Was die vier Sensoren gerade sehen"],
  noise: ["Höhe & Rauschen", "Wie hoch etwas über dem Boden ist und wie stark die Messwerte schwanken"],
  sim: ["Auslösung (Simulation)", "Was das Gerät mit diesen Messwerten getan hätte, nach denselben Regeln wie die Firmware"],
};
function showView(name) {
  if (!VIEWS[name]) name = "live";
  set.view = name; saveSettings();
  for (const b of document.querySelectorAll(".nav button")) {
    if (b.dataset.view === name) b.setAttribute("aria-current", "page"); else b.removeAttribute("aria-current");
  }
  for (const v of document.querySelectorAll(".view")) v.hidden = v.id !== "view-" + name;
  for (const f of document.querySelectorAll("[data-for]")) f.hidden = f.dataset.for !== name;
  $("view-title").textContent = VIEWS[name][0];
  $("view-desc").textContent = VIEWS[name][1];
  hideHover();
}
for (const b of document.querySelectorAll(".nav button")) b.onclick = () => showView(b.dataset.view);

let hover = null;
function bindHover(elem, kind, i) {
  elem.addEventListener("pointermove", (e) => { hover = { kind, i, x: e.clientX, y: e.clientY }; });
  elem.addEventListener("pointerleave", hideHover);
}
function hideHover() { hover = null; ui.hideTip(); }

addEventListener("keydown", (e) => {
  if (e.ctrlKey || e.metaKey || e.altKey || /^(INPUT|SELECT|TEXTAREA)$/.test(e.target.tagName)) return;
  if (e.key === " " && !$("pause").disabled) { e.preventDefault(); $("pause").click(); }
  else if (e.key === "1" || e.key === "2" || e.key === "3") showView(["live", "noise", "sim"][+e.key - 1]);
});

ui.confirmButton($("reset"), "Wirklich alles löschen?", () => {
  store.clear();
  set = { ...DEFAULTS };
  syncSettings();
  showView("live");
  autoMax.reset(); autoH.reset(); legendKey = "";
  if (mode === "saved") { resetData(); setState("off", "nicht verbunden", "Gerät per USB anschließen und verbinden."); }
  else simReplay();
  toast("Einstellungen und gespeicherte Messwerte gelöscht.", "success");
});

/* ================================================================ main loop */
function colors() {
  return { text: css("--text"), text3: css("--text-3"), grid: css("--grid"), axis: css("--axis"), data: css("--data"),
           unknown: css("--unknown"), surface: css("--surface"), font: css("--font") || "system-ui, sans-serif" };
}
let rateAt = -1e9;
function frame(now) {
  const C = colors();
  updateAuto(now);
  const cur = S.map((x, i) => (x.present ? current(i) : null));
  if (now - rateAt > 250) {
    rateAt = now;
    const r = cur.reduce((a, c) => a + (c ? c.rate : 0), 0);
    $("rate").hidden = !running() || !cfg;
    $("rate").textContent = r + " Messungen/s";
  }
  if (set.view === "live") { drawTop(cur); drawSide(cur); drawWf(C); drawLegend(); drawTable(cur, now); }
  else if (set.view === "noise") drawHeights(now, C);
  else { drawSim(C); drawSimText(now); drawSimLegend(); }
  if (hover) {
    if (hover.kind === "sensor") sensorTip(cur);
    else if (hover.kind === "curve") curveTip();
    else if (hover.kind === "sim") simTipAt();
  }
  requestAnimationFrame(frame);
}
darkMq.addEventListener("change", () => { legendKey = ""; simLegendKey = ""; });

resetData();
syncSettings();
const qs = new URLSearchParams(location.search);
showView(qs.get("tab") || qs.get("view") || set.view);
if (qs.has("demo")) startDemo();                         /* reptrap-live.html?demo */
else if (restoreSession()) toast("Die letzte Aufnahme vom " + dateTxt(savedAt) + " wurde geladen.", "info");
else setState("off", "nicht verbunden", "Gerät per USB anschließen und verbinden.");
requestAnimationFrame(frame);
