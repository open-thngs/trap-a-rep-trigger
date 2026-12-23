/* RepTrap tools: small shared helpers (no libraries). */
"use strict";

const ui = (() => {
  const $ = (id) => document.getElementById(id);

  /* ------------------------------------------------------------ toasts: feedback for every action */
  function toast(text, type = "info", ms) {
    let box = $("toasts");
    if (!box) { box = document.createElement("div"); box.id = "toasts"; box.className = "toasts"; document.body.append(box); }
    box.setAttribute("aria-live", "polite");
    const t = document.createElement("div");
    t.className = "toast " + type;
    t.setAttribute("role", type === "error" ? "alert" : "status");
    const i = document.createElement("span");
    i.className = "i";
    i.textContent = type === "success" ? "✓" : type === "error" ? "!" : "i";
    const m = document.createElement("span");
    m.textContent = text;
    const x = document.createElement("button");
    x.className = "x"; x.textContent = "✕"; x.title = "Schließen"; x.setAttribute("aria-label", "Schließen");
    t.append(i, m, x);
    box.append(t);
    while (box.children.length > 4) box.firstChild.remove();
    const close = () => { t.classList.add("out"); setTimeout(() => t.remove(), 200); };
    x.onclick = close;
    setTimeout(close, ms || (type === "error" ? 7000 : 3500));
  }

  /* ------------------------------------------------------------ localStorage with a prefix */
  function store(prefix) {
    const key = (k) => prefix + "." + k;
    return {
      get(k, def) {
        try { const v = localStorage.getItem(key(k)); return v == null ? def : JSON.parse(v); } catch (e) { return def; }
      },
      /* returns false if the browser refused (full, or storage blocked) */
      set(k, v) {
        try { localStorage.setItem(key(k), JSON.stringify(v)); return true; } catch (e) { return false; }
      },
      del(k) { try { localStorage.removeItem(key(k)); } catch (e) { /* blocked */ } },
      clear() {
        try {
          for (let i = localStorage.length - 1; i >= 0; i--) {
            const k = localStorage.key(i);
            if (k && k.startsWith(prefix + ".")) localStorage.removeItem(k);
          }
        } catch (e) { /* blocked */ }
      },
    };
  }

  /* ------------------------------------------------------------ two-step button for destructive actions */
  function confirmButton(btn, question, action) {
    const label = btn.textContent;
    let timer = null;
    const restore = () => { clearTimeout(timer); timer = null; btn.textContent = label; btn.classList.remove("btn-confirm"); };
    btn.addEventListener("click", () => {
      if (!timer) {
        btn.textContent = question;
        btn.classList.add("btn-confirm");
        timer = setTimeout(restore, 4000);
        return;
      }
      restore();
      action();
    });
    btn.addEventListener("blur", () => { if (timer) restore(); });
  }

  /* ------------------------------------------------------------ tooltip */
  function tip(html, x, y) {
    const t = $("tip");
    t.innerHTML = html;
    t.hidden = false;
    const r = t.getBoundingClientRect();
    let left = x + 14, top = y + 14;
    if (left + r.width > innerWidth - 8) left = x - r.width - 14;
    if (top + r.height > innerHeight - 8) top = y - r.height - 14;
    t.style.left = Math.max(8, left) + "px";
    t.style.top = Math.max(8, top) + "px";
  }
  function hideTip() { const t = $("tip"); if (t) t.hidden = true; }
  const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));
  const tipRow = (k, v) => `<div class="r"><span>${esc(k)}</span><b>${esc(v)}</b></div>`;
  const tipHead = (s) => `<div class="v">${esc(s)}</div>`;

  /* ------------------------------------------------------------ numbers (German) */
  const fmt = (v, d = 0) => (v == null || !isFinite(v) ? "–" : v.toLocaleString("de-DE", { minimumFractionDigits: d, maximumFractionDigits: d }));
  const css = (name) => getComputedStyle(document.documentElement).getPropertyValue(name).trim();

  /* canvas pixel size follows the layout; returns false while it is hidden */
  function sizeCanvas(c) {
    const dpr = devicePixelRatio || 1, w = Math.round(c.clientWidth * dpr), h = Math.round(c.clientHeight * dpr);
    if (!w || !h) return false;
    if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
    return true;
  }

  return { $, toast, store, confirmButton, tip, hideTip, esc, tipRow, tipHead, fmt, css, sizeCanvas };
})();
