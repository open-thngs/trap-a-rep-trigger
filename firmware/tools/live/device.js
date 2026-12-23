/* RepTrap Live: operating the device over the same USB connection (console commands).
 *
 * The stream ("live" or "watch") and console commands share one port: a command stops the stream,
 * waits for the prompt, runs, and the stream starts again. Settings are the firmware's "config" table (main
 * components/rt_config/config_table.c); "config get" lists value, range, default and whether a change
 * makes the device measure the ground again ("recalibrates").
 *
 * Without a device (demo, saved recording) the trigger settings change the simulation only.
 * Uses the globals of live.js (send, waitFor, port, mode, S, dev, W, devQueue, startStream, stopStream, ...).
 */
"use strict";

/* ================================================================ the settings, in words */
/* min / max / def / recal mirror config_table.c; "config get" overrides them with the device's values */
const PM = (g, label, unit, help, min, max, def, recal, extra = {}) => ({ g, label, unit, help, min, max, def, recal, ...extra });
const META = {
  mode: PM("run", "Bei einem Tier", "", "was das Gerät tut", 0, 2, 0, true, { choices: [[0, "Foto"], [1, "Zählen (ohne Kamera)"], [2, "Foto und Zählen"]] }),
  profile: PM("run", "Messtempo", "", "schneller = reagiert früher, braucht mehr Strom", 0, 4, 0, true,
    { choices: [[4, "Maximal – alle 12 ms"], [2, "Schnell – alle 20 ms"], [1, "Mittel – alle 50 ms"], [0, "Sparsam – alle 100 ms"], [3, "Eigene Werte (Messung)"]] }),
  confirm_count: PM("trig", "Bestätigung", "Mess.", "so viele weitere Messungen müssen das Tier auch sehen", 0, 5, 1, false),
  min_margin_mm: PM("trig", "Mindestabstand", "mm", "Schwelle liegt mindestens so weit unter dem Boden", 1, 500, 3, true),
  k_sigma_x10: PM("trig", "Abstand aus dem Rauschen", "× σ", "Schwelle = Boden − k × Rauschen, wenn das mehr ist", 0, 200, 20, true, { scale: 10 }),
  margin_pct_x10: PM("trig", "Abstand in Prozent", "%", "vom Bodenabstand, wenn das mehr ist (0 = aus)", 0, 500, 0, true, { scale: 10 }),
  max_range_mm: PM("trig", "Schwelle ohne Boden", "mm", "kein Boden in Reichweite: alles näher löst aus", 10, 4000, 1300, true),
  series_interval_ms: PM("cam", "Abstand der Serienfotos", "ms", "solange das Tier da ist", 200, 60000, 3000, false),
  series_max: PM("cam", "Fotos je Serie", "Fotos", "danach Pause, bis der Bereich frei war", 1, 1000, 20, false),
  focus_lead_ms: PM("cam", "Fokus vor dem Auslösen", "ms", "", 0, 2000, 10, false),
  shutter_pulse_ms: PM("cam", "Auslöse-Impuls", "ms", "", 10, 5000, 500, false),
  keepalive_s: PM("cam", "Kamera wach halten", "s", "Fokus-Impuls alle … s (0 = aus)", 0, 3600, 0, false),
  count_gap_ms: PM("count", "Ereignis endet nach", "ms", "so lange nichts mehr unter der Schwelle", 100, 60000, 1000, false),
  count_merge_ms: PM("count", "Gleiches Tier innerhalb", "ms", "Nachbarsensor sah es so kurz davor (0 = nie)", 0, 5000, 300, false),
  inter_measurement_ms: PM("meas", "Messintervall", "ms", "Messtempo wird dann „Eigene Werte“", 10, 60000, 100, true),
  macro_period: PM("meas", "Messdauer", "", "Makroperiode: höher = weniger Rauschen, mehr Strom", 1, 200, 150, true),
  sigma_thresh_mm: PM("meas", "Gültig bis Sigma", "mm", "unsicherere Messungen gelten als ungültig", 1, 16383, 45, true),
  signal_thresh_kcps: PM("meas", "Gültig ab Signal", "kcps", "schwächere Echos gelten als ungültig", 1, 16383, 1600, true),
  roi: PM("meas", "Messfeld-Breite", "SPADs", "16 = volles Feld (18°)", 4, 16, 16, true),
  max_sd_x10: PM("ground", "Ruhiger Boden bis", "mm σ", "mehr Rauschen: Sensor gilt als „unruhig“", 1, 5000, 150, true, { scale: 10 }),
  stale_after_min: PM("ground", "Unbewegtes wird Boden nach", "min", "0 = nie", 0, 1440, 10, false),
  stale_band_mm: PM("ground", "Als unbewegt gilt", "± mm", "", 1, 200, 8, false),
  rebaseline_h: PM("ground", "Boden neu messen alle", "h", "0 = nie", 0, 168, 6, false),
  setup_countdown_s: PM("misc", "Wartezeit vor dem Messen", "s", "nach dem Einschalten: Hände weg", 0, 120, 3, false),
  walktest_s: PM("misc", "Dauer Gehtest", "s", "", 0, 3600, 60, false),
  walktest_cam: PM("misc", "Kamera beim Gehtest", "", "", 0, 1, 0, false, { choices: [[0, "aus"], [1, "löst aus"]] }),
  led_in_field: PM("misc", "LED im Feld", "", "", 0, 1, 0, false, { choices: [[0, "aus"], [1, "blinkt bei Auslösung"]] }),
  temp_check_min: PM("misc", "Temperatur prüfen alle", "min", "", 1, 1440, 30, false),
  temp_delta_c: PM("misc", "Neu einstellen ab", "°C", "Temperaturänderung", 1, 50, 8, false),
};
const GROUPS = { run: "Betrieb", trig: "Auslösung", cam: "Fotos und Kamera", count: "Zählen", meas: "Messung", ground: "Hintergrund", misc: "Einrichtung und Sonstiges" };
/* the settings that decide when the device triggers (simulation view) */
const SIM_FIELDS = ["mode", "confirm_count", "min_margin_mm", "k_sigma_x10", "series_interval_ms", "series_max", "count_gap_ms", "count_merge_ms"];
/* what the simulation can follow without a device */
const LOCAL_OK = new Set([...SIM_FIELDS, "margin_pct_x10"]);
/* order of sending: a profile sets interval and macro period, so it goes first */
const SEND_FIRST = ["profile", "mode"];

const devc = { values: {}, loaded: false, status: null, clock: null, statusAt: null };
function defaults() { const v = {}; for (const k in META) v[k] = META[k].def; return v; }
devc.values = defaults();

const connected = () => !!port;
const local = () => !port && (mode === "demo" || demoPaused || mode === "saved");
const shown = (name, v) => (META[name].scale ? fmt(v / META[name].scale, 1) : String(v));

/* ================================================================ command channel */
let devBusy = false;

/* one console command; the prompt must be there. Returns the output without echo and prompt. */
async function rawCmd(line, ms = 8000) {
  let buf = "";
  rawHook = (t) => { buf += t; };
  try {
    await send(line + "\r");
    if (!(await waitFor(() => buf.includes("\n") && /reptrap>\s*$/.test(buf), ms))) throw new Error("Das Gerät hat nicht geantwortet („" + line + "“).");
  } finally { rawHook = null; }
  const lines = buf.replace(/\r/g, "").split("\n");
  if (lines.length && lines[0].trim().endsWith(line)) lines.shift();
  lines.pop();
  const out = lines.join("\n");
  if (/Command returned non-zero error code/.test(out)) {
    const msg = lines.find((l) => l.trim() && !/^Command returned/.test(l)) || "Fehler";
    throw new Error(({ "value out of range": "Wert außerhalb des erlaubten Bereichs", "unknown parameter": "unbekannte Einstellung" })[msg.trim()] || msg.trim());
  }
  return out;
}

/* stop the stream, run fn with the prompt there, start the stream again (the one the view needs) */
function withDevice(busyText, fn) {
  return devQueue(async () => {
    if (!port) throw new Error("Kein Gerät verbunden.");
    const wasOn = streaming();
    devBusy = true; renderForms(false);
    quietPause = true;
    try {
      if (wasOn) await stopStream();
      setState("paused", busyText, "Danach geht die Anzeige weiter.");
      promptSeen = false;
      for (let k = 0; k < 6 && !promptSeen; k++) { await send("\r"); await waitFor(() => promptSeen, 700); }
      if (!promptSeen) throw new Error("Das Gerät antwortet nicht.");
      return await fn();
    } finally {
      quietPause = false; devBusy = false;
      if (port) {
        if (wasOn) await startStream(true);
        else setState("paused", "pausiert", "Weiter startet die Anzeige wieder.");
      }
      renderForms(false);
    }
  });
}

/* ================================================================ reading the answers */
function parseConfig(txt) {
  const v = {};
  for (const l of txt.split("\n")) {
    const m = l.match(/^\s*(\w+)\s*=\s*(-?\d+)\s*\[(-?\d+)\.\.(-?\d+), default (-?\d+)(, recalibrates)?\]/);
    if (!m) continue;
    v[m[1]] = +m[2];
    if (META[m[1]]) Object.assign(META[m[1]], { min: +m[3], max: +m[4], def: +m[5], recal: !!m[6] });
  }
  return v;
}
function parseStatus(txt) {
  const o = { rows: {}, sensors: [] };
  for (const l of txt.split("\n")) {
    let m = l.match(/^\s+(\d): (\w+)\s+valid\s+(\d+)%\s+mean\s+(\d+) mm\s+sd ([\d.]+)\s+low\s+(\d+)\s+margin\s+(\d+)\s+threshold\s+(\d+) mm/);
    if (m) { o.sensors.push({ n: +m[1], kind: m[2], valid: +m[3], mean: +m[4], sd: +m[5], low: +m[6], margin: +m[7], thr: +m[8] }); continue; }
    if ((m = l.match(/^\s+(\d): missing/))) { o.sensors.push({ n: +m[1], kind: "missing" }); continue; }
    if ((m = l.match(/^(\w+)\s{2,}(.*)$/))) o.rows[m[1]] = m[2].trim();
  }
  return o;
}
function parseClock(txt) {
  const m = txt.match(/\((\d+)\)/);
  return { unix: m ? +m[1] : null, set: !/not set/.test(txt), at: Date.now() };
}

async function devRefresh(quietToast) {
  await withDevice("liest Einstellungen …", async () => {
    devc.values = { ...defaults(), ...parseConfig(await rawCmd("config get")) };
    devc.status = parseStatus(await rawCmd("status"));
    devc.clock = parseClock(await rawCmd("time"));
    devc.loaded = true; devc.statusAt = Date.now();
  });
  renderForms(true);
  if (!quietToast) toast("Zustand und Einstellungen vom Gerät gelesen.", "success");
}

/* called by live.js when the prompt is there, before a stream starts */
async function devOnPrompt() {
  try {
    devc.values = { ...defaults(), ...parseConfig(await rawCmd("config get")) };
    devc.status = parseStatus(await rawCmd("status"));
    devc.clock = parseClock(await rawCmd("time"));
    devc.loaded = true; devc.statusAt = Date.now();
  } catch (e) { devc.loaded = false; }
  renderForms(true);
}
function devOnClose() { devc.loaded = false; devc.status = null; devc.clock = null; renderForms(true); }
function devOnDemo() {
  devc.values = { ...defaults(), mode: dev.mode, profile: 4, inter_measurement_ms: 12, macro_period: 50, confirm_count: dev.confirm };
  renderForms(true);
}
/* a saved recording keeps the values it was made with */
function devSnapshot() { return devc.values; }
function devRestore(v) { devc.values = { ...defaults(), ...(v || {}) }; renderForms(true); }

/* ================================================================ changing settings */
async function applyChanges(changes, form) {
  if (!changes.length) return;
  if (local()) return applyLocal(changes);
  if (!port) { toast("Kein Gerät verbunden. Erst verbinden oder die Demo starten.", "error"); return; }
  const recal = changes.some(([n]) => META[n].recal);
  const before = { ...devc.values };
  changes.sort((a, b) => rank(a[0]) - rank(b[0]));
  if (recal) toast("Das Gerät misst danach den Boden neu. Bitte nichts unter das Gerät halten.", "info");
  const failed = [];
  try {
    await withDevice(recal ? "speichert, misst Boden neu …" : "speichert …", async () => {
      for (const [n, v] of changes) {
        try { await rawCmd(`config set ${n} ${v}`, META[n].recal ? 60000 : 8000); }
        catch (e) { failed.push(META[n].label + ": " + e.message); }
      }
      devc.values = { ...defaults(), ...parseConfig(await rawCmd("config get")) };
      devc.status = parseStatus(await rawCmd("status"));
      devc.statusAt = Date.now();
    });
  } catch (e) { toast("Nicht gespeichert: " + e.message, "error"); return; }
  forms[form].pending = {};
  renderForms(true);
  const asked = new Set(changes.map((c) => c[0]));
  const also = Object.keys(META).filter((k) => !asked.has(k) && before[k] !== devc.values[k]).map((k) => `${META[k].label} → ${valueText(k, devc.values[k])}`);
  if (failed.length) toast("Nicht übernommen: " + failed.join("; "), "error");
  const ok = changes.length - failed.length;
  if (ok) toast(`${ok} Einstellung${ok > 1 ? "en" : ""} im Gerät gespeichert` + (recal ? ", Boden neu gemessen." : ".") +
    (also.length ? " Dabei angepasst: " + also.join(", ") + "." : ""), "success", also.length ? 7000 : undefined);
}
const rank = (n) => { const k = SEND_FIRST.indexOf(n); return k < 0 ? 9 : k; };

/* without a device: the simulation follows the new values (thresholds computed like detector.c) */
function applyLocal(changes) {
  const bad = changes.filter(([n]) => !LOCAL_OK.has(n));
  const use = changes.filter(([n]) => LOCAL_OK.has(n));
  for (const [n, v] of use) devc.values[n] = v;
  const V = devc.values;
  dev = { ...dev, mode: V.mode, confirm: V.confirm_count, serInt: V.series_interval_ms, serMax: V.series_max, gap: V.count_gap_ms, merge: V.count_merge_ms };
  if (use.some(([n]) => META[n].recal)) {
    for (let i = 0; i < N; i++) {
      const b = S[i].base;
      if (!b || !(b.thr > 0) || !(b.mean > 0)) continue;
      const base0 = b.thr + b.margin;
      const margin = Math.ceil(Math.max(V.min_margin_mm, (V.k_sigma_x10 / 10) * b.sd, (V.margin_pct_x10 / 1000) * b.mean));
      S[i].base = { ...b, margin, thr: Math.max(0, Math.min(V.max_range_mm, base0 - margin)) };
    }
  }
  for (const f of Object.values(forms)) for (const [n] of use) delete f.pending[n];
  simReplay(); updateDevInfo(); legendKey = "";
  renderForms(true);
  if (use.length) toast("Nur in der Simulation geändert (kein Gerät verbunden). Die letzten 60 s sind neu berechnet.", "success");
  if (bad.length) toast("Ohne Gerät nicht möglich: " + bad.map(([n]) => META[n].label).join(", "), "error");
}

/* ================================================================ forms (device view and simulation card share the code) */
const esc = ui.esc;
const valueText = (n, v) => (META[n].choices ? (META[n].choices.find((c) => c[0] === v) || [0, v])[1] : shown(n, v) + (META[n].unit ? " " + META[n].unit : ""));
const forms = {};
function fieldHTML(n, form) {
  const m = META[n], id = form + "-" + n;
  const input = m.choices
    ? `<select class="control" id="${id}" data-p="${n}">${m.choices.map(([v, t]) => `<option value="${v}">${esc(t)}</option>`).join("")}</select>`
    : `<div class="unit" data-unit="${esc(m.unit)}"><input type="text" class="control num" id="${id}" data-p="${n}" inputmode="decimal" autocomplete="off"></div>`;
  return `<div class="pf${m.choices ? " wide" : ""}" data-p="${n}"><label for="${id}"><span class="pl">${esc(m.label)}<span class="chg" hidden></span></span>` +
    (m.help ? `<span class="ph">${esc(m.help)}</span>` : "") + `</label>${input}<div class="err" hidden></div></div>`;
}
function makeForm(form, el, names, bar, opts = {}) {
  const help = document.createElement("div");
  help.className = "phelp";
  el.after(help);
  forms[form] = { el, names, bar, help, pending: {}, opts };
  if (opts.grouped) {
    const by = {};
    for (const n of names) (by[META[n].g] ||= []).push(n);
    el.innerHTML = Object.keys(GROUPS).filter((g) => by[g]).map((g) =>
      `<section class="pgroup"><h3>${GROUPS[g]}</h3>${by[g].map((n) => fieldHTML(n, form)).join("")}</section>`).join("");
  } else el.innerHTML = names.map((n) => fieldHTML(n, form)).join("");
  for (const inp of el.querySelectorAll("[data-p]")) {
    if (inp.classList.contains("pf")) continue;
    const n = inp.dataset.p;
    const upd = () => { readField(form, n); renderBar(form); };
    inp.addEventListener(inp.tagName === "SELECT" ? "change" : "input", upd);
    inp.addEventListener("keydown", (e) => {
      if (e.key === "Enter") { e.preventDefault(); upd(); submit(form); }
      else if (e.key === "Escape") { delete forms[form].pending[n]; fillField(form, n); renderBar(form); }
    });
  }
  const hint = (n) => { help.innerHTML = n ? helpText(n) : HELP0; };
  hint(null);
  el.addEventListener("pointerover", (e) => { const r = e.target.closest(".pf"); if (r) hint(r.dataset.p); });
  el.addEventListener("focusin", (e) => { const r = e.target.closest(".pf"); if (r) hint(r.dataset.p); });
  bar.querySelector("[data-act=apply]").onclick = () => submit(form);
  bar.querySelector("[data-act=undo]").onclick = () => { forms[form].pending = {}; renderForms(true); toast("Änderungen verworfen.", "info"); };
}
const HELP0 = "Auf ein Feld zeigen: hier steht, was es bewirkt, was erlaubt ist und was der Standard ist.";
function helpText(n) {
  const m = META[n];
  const range = m.choices ? "" : ` Erlaubt ${shown(n, m.min)} bis ${shown(n, m.max)}${m.unit ? " " + esc(m.unit) : ""}.`;
  return `<b>${esc(m.label)}</b>${m.help ? ": " + esc(m.help) : ""}.${range} Standard: ${esc(valueText(n, m.def))}.` +
    (m.recal ? " Ändern lässt das Gerät den Boden neu messen." : "") + (!port && !LOCAL_OK.has(n) ? " Ohne Gerät nicht änderbar." : "");
}
/* validates the input: pending[n] = value to send, or {err} */
function readField(form, n) {
  const f = forms[form], m = META[n], inp = f.el.querySelector(`#${form}-${n}`);
  const cur = devc.values[n];
  let v, err = null;
  if (m.choices) v = +inp.value;
  else {
    const raw = inp.value.trim().replace(",", ".");
    const num = Number(raw);
    if (raw === "" || !isFinite(num)) err = "Bitte eine Zahl eingeben";
    else {
      v = Math.round(num * (m.scale || 1));
      if (!m.scale && !Number.isInteger(num)) err = "Bitte eine ganze Zahl";
      else if (v < m.min || v > m.max) err = `Erlaubt: ${shown(n, m.min)} bis ${shown(n, m.max)}${m.unit ? " " + m.unit : ""}`;
    }
  }
  if (err) f.pending[n] = { err };
  else if (v === cur) delete f.pending[n];
  else f.pending[n] = { v };
  markField(form, n);
}
function markField(form, n) {
  const f = forms[form], row = f.el.querySelector(`.pf[data-p="${n}"]`), p = f.pending[n];
  row.classList.toggle("invalid", !!(p && p.err));
  row.classList.toggle("dirty", !!(p && !p.err));
  const e = row.querySelector(".err");
  e.hidden = !(p && p.err); e.textContent = p && p.err ? p.err : "";
  const v = devc.values[n], chg = row.querySelector(".chg");
  chg.hidden = v === META[n].def;
  chg.title = "geändert, Standard: " + valueText(n, META[n].def);
  const dis = devBusy || (!port && !(local() && LOCAL_OK.has(n)));
  for (const c of row.querySelectorAll(".control")) c.disabled = dis;
}
function fillField(form, n) {
  const inp = forms[form].el.querySelector(`#${form}-${n}`);
  const v = devc.values[n];
  inp.value = META[n].choices ? String(v) : shown(n, v);
  markField(form, n);
}
function renderBar(form) {
  const f = forms[form], list = Object.entries(f.pending);
  const errs = list.filter(([, p]) => p.err).length, ok = list.length - errs;
  const recal = list.some(([n, p]) => !p.err && META[n].recal);
  f.bar.hidden = !list.length;
  f.bar.querySelector("[data-act=text]").textContent = errs ? `${errs} ungültige Eingabe${errs > 1 ? "n" : ""}`
    : `${ok} Änderung${ok > 1 ? "en" : ""}` + (local() ? " · nur Simulation" : recal ? " · Gerät misst danach den Boden neu" : "");
  f.bar.querySelector("[data-act=apply]").disabled = !!errs || !ok || devBusy;
}
function submit(form) {
  const f = forms[form], list = Object.entries(f.pending);
  if (!list.length) return;
  if (list.some(([, p]) => p.err)) { toast("Bitte erst die rot markierten Eingaben korrigieren.", "error"); return; }
  applyChanges(list.map(([n, p]) => [n, p.v]), form);
}
/* reset: drop typed values that the device now has anyway; fields without a typed value show the device's */
function renderForms(reset) {
  for (const [form, f] of Object.entries(forms)) {
    if (reset) for (const n of Object.keys(f.pending)) if (!f.pending[n].err && f.pending[n].v === devc.values[n]) delete f.pending[n];
    for (const n of f.names) if (!f.pending[n]) fillField(form, n); else markField(form, n);
    renderBar(form);
  }
  renderDevice();
  renderSimInfo();
}

/* ================================================================ device view */
const PROFILE_TXT = { eco: "Sparsam", balanced: "Mittel", fast: "Schnell", custom: "Eigene Werte", max: "Maximal" };
function statusRows() {
  const r = devc.status ? devc.status.rows : {}, rows = [];
  if (r.mode) { const [svc, m] = r.mode.split(", "); rows.push(["Betrieb", (/service/.test(svc) ? "am USB (Service)" : "im Feld") + " · " + ({ photo: "Foto", count: "Zählen", both: "Foto und Zählen" }[m] || m)]); }
  const st = mode === "watch" && W.state ? W.state : r.state;   /* while watching: as it happens */
  if (st) rows.push(["Zustand", (STATE_TXT[st] || st) + (mode === "watch" ? " (jetzt)" : "")]);
  if (r.profile) { const m = r.profile.match(/^(\w+), interval (\d+) ms, macro period (\d+)/); rows.push(["Messtempo", m ? `${PROFILE_TXT[m[1]] || m[1]} · alle ${m[2]} ms · Messdauer ${m[3]}` : r.profile]); }
  if (r.temp) { const m = r.temp.match(/([\d.]+) C \(calibrated at ([\d.]+) C\)/); rows.push(["Temperatur", m ? `${fmt(+m[1], 1)} °C (Boden gemessen bei ${fmt(+m[2], 1)} °C)` : r.temp]); }
  if (r.photos) { const m = r.photos.match(/(\d+) triggers, (\d+) series photos, (\d+) rejected/); rows.push(["Fotos", m ? `${m[1]} ausgelöst, ${m[2]} Serienfotos, ${m[3]} verworfen` : r.photos]); }
  if (r.latency) { const m = r.latency.match(/last (\d+) ms, mean (\d+), min (\d+), max (\d+) ms over (\d+)/); rows.push(["Verzögerung", m ? `zuletzt ${m[1]} ms, Mittel ${m[2]} ms (${m[3]}–${m[4]}) aus ${m[5]} Fotos` : r.latency]); }
  if (r.counted) { const m = r.counted.match(/(\d+) sensor events, (\d+) animals/); rows.push(["Zählung", m ? `${m[2]} Tiere aus ${m[1]} Sensor-Ereignissen` : r.counted]); }
  if (devc.clock) {
    const c = devc.clock;
    if (!c.set || c.unix == null) rows.push(["Uhr", "<span class=\"warn-t\">nicht gestellt</span> – Zeitstempel beim Zählen fehlen"]);
    else {
      const diff = c.unix - Math.round(c.at / 1000);
      rows.push(["Uhr", new Date(c.unix * 1000).toLocaleString("de-DE") + (Math.abs(diff) <= 2 ? " · stimmt" : ` · ${Math.abs(diff)} s ${diff > 0 ? "vor" : "nach"}`)]);
    }
  }
  return rows;
}
function renderDevice() {
  const has = connected() && devc.loaded, demoLike = local();
  $("dev-empty").hidden = has || demoLike;
  $("dev-main").hidden = !(has || demoLike);
  $("dev-local").hidden = !demoLike;
  for (const b of document.querySelectorAll("[data-dev-act]")) b.disabled = !has || devBusy;
  $("dev-refresh").disabled = !connected() || devBusy;
  if (!(has || demoLike)) return;
  const rows = has ? statusRows() : [["Betrieb", mode === "saved" ? "gespeicherte Aufnahme" : "Demo (simuliert)"]];
  $("dev-status").innerHTML = rows.map(([k, v]) => `<dt>${esc(k)}</dt><dd>${v.startsWith("<span") ? v : esc(v)}</dd>`).join("");
  const sens = has && devc.status ? devc.status.sensors : S.map((x, i) => (x.base ? { n: i + 1, ...x.base } : { n: i + 1, kind: "none" }));
  $("dev-sensors").innerHTML = sens.map((s) => s.kind === "missing" || s.kind === "none"
    ? `<tr><td>${s.n}</td><td class="l muted" colspan="5">${s.kind === "missing" ? "nicht gefunden" : "–"}</td></tr>`
    : `<tr><td>${s.n}</td><td class="l">${esc(KIND[s.kind] || s.kind)}</td><td>${s.mean} mm</td><td>${fmt(s.sd, 1)} mm</td><td>${s.margin} mm</td><td>${s.thr} mm</td></tr>`).join("");
  $("dev-asof").textContent = has && devc.statusAt ? "gelesen " + new Date(devc.statusAt).toLocaleTimeString("de-DE") : "";
}

/* the trigger cards (simulation, device at work): thresholds the settings produce */
function renderSimInfo() {
  const parts = S.map((x, i) => (x.present && x.base && x.base.thr > 0 ? `${i + 1}: ${x.base.thr}` : null)).filter(Boolean);
  const thr = parts.length ? "Schwelle je Sensor (mm) – " + parts.join(" · ") : "Schwellen: noch keine Messwerte";
  $("simdev-thr").textContent = $("wdev-thr").textContent = thr;
  $("simdev-src").textContent = port ? (devc.loaded ? "wird im Gerät gespeichert" : "Gerät wird gelesen …") : local() ? "nur Simulation (kein Gerät)" : "Gerät verbinden oder Demo starten";
  $("wdev-src").textContent = port ? (devc.loaded ? "wird im Gerät gespeichert, wirkt sofort" : "Gerät wird gelesen …") : "kein Gerät verbunden";
}

/* ================================================================ actions */
function act(btn, busyText, line, ms, done) {
  $(btn).onclick = async () => {
    try {
      let out;
      await withDevice(busyText, async () => {
        out = await rawCmd(line(), ms);
        devc.status = parseStatus(await rawCmd("status"));
        devc.clock = parseClock(await rawCmd("time"));
        devc.statusAt = Date.now();
      });
      renderDevice();
      done(out);
    } catch (e) { toast(e.message, "error"); }
  };
}
act("dev-cal", "misst den Boden neu …", () => "calibrate", 60000, () => toast("Boden neu gemessen. Die Schwellen sind aktualisiert.", "success"));
act("dev-photo", "löst aus …", () => "trigger", 10000, () => toast("Testfoto ausgelöst (Fokus, dann Verschluss).", "success"));
act("dev-clock", "stellt die Uhr …", () => "time set " + Math.floor(Date.now() / 1000), 8000,
  () => toast("Uhr gestellt: " + new Date().toLocaleString("de-DE") + ".", "success"));
$("dev-cal").addEventListener("click", () => toast("Bitte nichts unter das Gerät halten, es misst den Boden.", "info"), { capture: true });
$("dev-refresh").onclick = () => devRefresh().catch((e) => toast(e.message, "error"));
ui.confirmButton($("dev-defaults"), "Wirklich alle auf Standard?", async () => {
  if (local()) { applyLocal(SIM_FIELDS.concat("margin_pct_x10").map((n) => [n, META[n].def])); return; }
  try {
    toast("Alle Einstellungen gehen auf Standard. Das Gerät misst danach den Boden neu.", "info");
    await withDevice("setzt zurück …", async () => {
      await rawCmd("config reset", 60000);
      devc.values = { ...defaults(), ...parseConfig(await rawCmd("config get")) };
      devc.status = parseStatus(await rawCmd("status"));
      devc.statusAt = Date.now();
    });
    for (const f of Object.values(forms)) f.pending = {};
    renderForms(true);
    toast("Alle Einstellungen stehen auf Standard.", "success");
  } catch (e) { toast(e.message, "error"); }
});
$("dev-connect").onclick = () => $("connect").click();
$("dev-demo").onclick = () => $("demo").click();

makeForm("dev", $("dev-form"), Object.keys(META), $("dev-bar"), { grouped: true });
makeForm("simdev", $("simdev-form"), SIM_FIELDS, $("simdev-bar"));
makeForm("wdev", $("wdev-form"), SIM_FIELDS, $("wdev-bar"));
renderForms(true);
