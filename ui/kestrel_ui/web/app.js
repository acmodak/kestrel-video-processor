// SPDX-License-Identifier: GPL-3.0-or-later
// Kestrel web UI. Controls are generated from the engine's settings schema;
// this file only decides grouping, wording and the live graphs.
"use strict";

// ---- layout & wording -----------------------------------------------------------

const TABS = [
  { id: "tone", title: "Tone mapping", groups: [
    ["Curve", ["tonemap.enabled", "tonemap.curve", "tonemap.brightness", "tonemap.contrast_recovery", "tonemap.knee_offset"]],
    ["Measuring", ["tonemap.percentile", "tonemap.min_peak_nits", "tonemap.max_peak_nits"]],
    ["Timing", ["tonemap.lookahead_frames", "tonemap.smoothing_frames", "tonemap.scene_low", "tonemap.scene_high"]],
  ]},
  { id: "shape", title: "Picture shape", groups: [
    ["Screen", ["aspect.screen_aspect", "aspect.anamorphic_factor", "aspect.mode", "aspect.vertical_anchor"]],
    ["Detection", ["aspect.auto_detect", "aspect.detect_threshold", "aspect.detect_hold_frames", "aspect.keep_subtitles"]],
    ["Non-linear stretch", ["aspect.nls_strength", "aspect.nls_center"]],
    ["Masks", ["aspect.mask_top", "aspect.mask_bottom", "aspect.mask_left", "aspect.mask_right"]],
    ["Geometry", ["geometry.enabled", "geometry.barrel", "geometry.points"]],
  ]},
  { id: "motion", title: "Motion", groups: [
    ["Interpolation", ["interp.enabled", "interp.mode", "interp.target_hz", "interp.strength"]],
    ["Motion estimation", ["interp.flow_backend", "interp.model_path", "interp.flow_width", "interp.confidence", "interp.scene_cut"]],
  ]},
  { id: "display", title: "Display", groups: [
    ["Display", ["display.output", "display.peak_nits", "display.black_nits", "display.gamma", "display.primaries"]],
    ["Mode", ["display.width", "display.height", "display.refresh_hz"]],
    ["Scaling", ["scaling.upscaler", "scaling.downscaler", "scaling.antiringing", "scaling.deband"]],
  ]},
  { id: "audio", title: "Audio", groups: [
    ["Output", ["audio.device", "audio.passthrough", "audio.delay_ms"]],
  ]},
  { id: "cal", title: "Calibration", groups: [
    ["3D LUT", ["calibration.enabled", "calibration.lut3d_path"]],
  ]},
  { id: "input", title: "Input", groups: [
    ["Source", ["input.source", "input.path", "input.loop", "input.hwdec", "input.decklink_device"]],
  ]},
  { id: "profiles", title: "Profiles", custom: renderProfiles },
  { id: "debug", title: "Debug", custom: renderDebug },
];

const LABELS = {
  "tonemap.enabled": ["Tone mapping", "Fit HDR to the display's real brightness"],
  "tonemap.curve": ["Curve shape", "Spline is the general-purpose default"],
  "tonemap.brightness": ["Brightness", "Stops; positive treats content as dimmer, so the picture gets brighter"],
  "tonemap.contrast_recovery": ["Contrast recovery", "Restores fine detail lost in compressed highlights"],
  "tonemap.knee_offset": ["Knee", "Where compression starts (BT.2390 / spline)"],
  "tonemap.percentile": ["Peak percentile", "Brightest share of pixels ignored when measuring"],
  "tonemap.min_peak_nits": ["Lowest peak", "Never fit a frame as if it were dimmer than this"],
  "tonemap.max_peak_nits": ["Highest peak", "Treat anything brighter as this"],
  "tonemap.lookahead_frames": ["Look-ahead", "Frames measured before they are shown (adds delay)"],
  "tonemap.smoothing_frames": ["Smoothing", "How slowly the curve relaxes after bright moments"],
  "tonemap.scene_low": ["Scene change from", "Average-light jump (% PQ) where blending starts"],
  "tonemap.scene_high": ["Hard cut at", "Average-light jump (% PQ) treated as a new scene"],
  "aspect.screen_aspect": ["Screen shape", "1.78 for 16:9, 2.35 / 2.40 for scope"],
  "aspect.anamorphic_factor": ["Anamorphic lens", "1.0 without a lens; 1.25, 1.33 or 1.5 with one"],
  "aspect.mode": ["Fit", "How the picture fills the screen"],
  "aspect.vertical_anchor": ["Vertical position", "Centre, or shift to the top / bottom"],
  "aspect.auto_detect": ["Detect black bars", "Follow the film's shape, including IMAX changes"],
  "aspect.detect_threshold": ["Bar threshold", "Rows darker than this count as bars (PQ)"],
  "aspect.detect_hold_frames": ["Hold before shrinking", "A smaller picture must last this many frames"],
  "aspect.keep_subtitles": ["Keep subtitles in view", "Shrink slightly so subtitles in a bar stay visible"],
  "aspect.nls_strength": ["NLS strength", "0 uniform stretch, 1 centre undistorted"],
  "aspect.nls_center": ["Protected centre", "Width kept (almost) unstretched"],
  "aspect.mask_top": ["Top"], "aspect.mask_bottom": ["Bottom"], "aspect.mask_left": ["Left"], "aspect.mask_right": ["Right"],
  "geometry.enabled": ["Geometry correction", "Keystone and lens distortion"],
  "geometry.barrel": ["Barrel / pincushion", "Negative values bow the edges inward"],
  "geometry.points": ["8-point keystone", "Move corners and edge centres (fraction of the screen)"],
  "interp.enabled": ["Interpolation", "Create in-between frames for smooth motion"],
  "interp.mode": ["Method", "Flow: motion-compensated; blend: cross-fade; repeat: off"],
  "interp.target_hz": ["Output rate", "Nearest exact multiple of the source is used"],
  "interp.strength": ["Smoothness", "Lower keeps some of the film's cadence"],
  "interp.flow_backend": ["Motion estimator", "TensorRT RIFE is the quality target"],
  "interp.model_path": ["Model / engine file"],
  "interp.flow_width": ["Estimation width", "Motion is measured at this width"],
  "interp.confidence": ["Confidence", "Below this, fall back to the real frame"],
  "interp.scene_cut": ["Scene cut", "Never blend across a cut this large"],
  "display.output": ["Signal sent", "SDR in BT.709 or BT.2020, or HDR10"],
  "display.peak_nits": ["Display peak", "Measured white, in nits"],
  "display.black_nits": ["Display black", "Measured black, in nits"],
  "display.gamma": ["Gamma (SDR)"],
  "display.primaries": ["Display gamut", "What the display really covers"],
  "display.width": ["Width"], "display.height": ["Height"],
  "display.refresh_hz": ["Refresh", "0 picks it from the source"],
  "scaling.upscaler": ["Upscaler"], "scaling.downscaler": ["Downscaler"],
  "scaling.antiringing": ["Anti-ringing"], "scaling.deband": ["Deband"],
  "calibration.enabled": ["Use 3D LUT"], "calibration.lut3d_path": ["LUT file (.cube)"],
  "input.source": ["Source"], "input.path": ["File"], "input.decklink_device": ["DeckLink device"],
  "input.loop": ["Loop file"],
  "input.hwdec": ["Hardware decoding", "Auto tries the Nvidia decoder first, then falls back to the CPU"],
  "audio.device": ["Audio device", "ALSA name of the HDMI output, e.g. hdmi:CARD=NVidia,DEV=0 (aplay -L lists them)"],
  "audio.passthrough": ["Bitstream", "Send Dolby / DTS untouched for the receiver to decode (Atmos, DTS:X)"],
  "audio.delay_ms": ["Lip sync", "Positive values delay the sound"],
};

// ---- state ------------------------------------------------------------------------

let schema = {}, settings = {}, status = null, tab = "tone";
const history = []; // {t, peak, target, cut}
const $ = (id) => document.getElementById(id);

async function api(path, opts = {}) {
  const r = await fetch("/api/" + path, {
    method: opts.method || "GET",
    headers: opts.body ? { "Content-Type": "application/json" } : {},
    body: opts.body ? JSON.stringify(opts.body) : undefined,
  });
  const j = await r.json();
  if (!r.ok) throw new Error(j.error || r.statusText);
  return j;
}

function toast(msg) {
  const t = $("toast");
  t.textContent = msg;
  t.classList.add("show");
  clearTimeout(toast.h);
  toast.h = setTimeout(() => t.classList.remove("show"), 2200);
}

const get = (obj, path) => path.split(".").reduce((o, k) => (o == null ? o : o[k]), obj);
function patchFor(path, value) {
  const keys = path.split("."), out = {};
  let o = out;
  keys.slice(0, -1).forEach((k) => (o = o[k] = {}));
  o[keys[keys.length - 1]] = value;
  return out;
}

const pending = new Map();
function change(path, value) {
  clearTimeout(pending.get(path));
  pending.set(path, setTimeout(async () => {
    try {
      settings = await api("settings", { method: "POST", body: patchFor(path, value) });
    } catch (e) { toast(e.message); }
  }, 120));
}

// ---- controls -----------------------------------------------------------------

function control(path) {
  const sc = schema[path];
  const v = get(settings, path);
  const [name, help] = LABELS[path] || [path.split(".").pop().replace(/_/g, " ")];
  const row = document.createElement("div");
  row.className = "row";
  row.innerHTML = `<div><span class="name">${name}</span>${help ? `<span class="help">${help}</span>` : ""}</div><div class="ctl"></div>`;
  const ctl = row.querySelector(".ctl");
  if (!sc) { ctl.textContent = "–"; return row; }

  if (sc.type === "bool") {
    ctl.innerHTML = `<label class="switch"><input type="checkbox" ${v ? "checked" : ""}><span></span></label>`;
    ctl.querySelector("input").onchange = (e) => change(path, e.target.checked);
  } else if (sc.type === "choice") {
    const s = document.createElement("select");
    sc.options.forEach((o) => s.add(new Option(o.replace(/_/g, " "), o, false, o === v)));
    s.onchange = () => change(path, s.value);
    ctl.append(s);
  } else if (sc.type === "float" || sc.type === "int") {
    const step = sc.type === "int" ? 1 : niceStep(sc.min, sc.max);
    ctl.innerHTML = `<input type="range" min="${sc.min}" max="${sc.max}" step="${step}" value="${v}"><input type="number" min="${sc.min}" max="${sc.max}" step="${step}" value="${fmt(v)}">`;
    const [r, n] = ctl.querySelectorAll("input");
    r.oninput = () => { n.value = fmt(+r.value); change(path, +r.value); };
    n.onchange = () => { r.value = n.value; change(path, +n.value); };
  } else if (sc.type === "string") {
    ctl.innerHTML = `<input type="text" value="${(v || "").replace(/"/g, "&quot;")}">`;
    ctl.querySelector("input").onchange = (e) => change(path, e.target.value);
  } else if (sc.type === "points8") {
    const names = ["Top left", "Top", "Top right", "Right", "Bottom right", "Bottom", "Bottom left", "Left"];
    const pts = JSON.parse(JSON.stringify(v));
    const box = document.createElement("div");
    box.className = "points";
    names.forEach((nm, i) => {
      box.insertAdjacentHTML("beforeend", `<span>${nm}</span><input type="number" step="0.001" min="-0.25" max="0.25" value="${pts[i][0]}" aria-label="${nm} x"><input type="number" step="0.001" min="-0.25" max="0.25" value="${pts[i][1]}" aria-label="${nm} y">`);
    });
    box.querySelectorAll("input").forEach((inp, k) => {
      inp.onchange = () => { pts[k >> 1][k & 1] = +inp.value; change(path, pts); };
    });
    ctl.append(box);
  }
  return row;
}

function niceStep(min, max) {
  const r = max - min;
  return r <= 1 ? 0.01 : r <= 20 ? 0.05 : r <= 500 ? 1 : 10;
}
function fmt(v) {
  if (typeof v !== "number") return v;
  if (Number.isInteger(v)) return String(v);
  const d = Math.abs(v) >= 1000 ? 0 : Math.abs(v) >= 100 ? 2 : 3;
  return v.toFixed(d).replace(/(\.\d*?)0+$/, "$1").replace(/\.$/, "");
}

function renderTabs() {
  const nav = $("tabs");
  nav.innerHTML = "";
  TABS.forEach((t) => {
    const b = document.createElement("button");
    b.textContent = t.title;
    b.setAttribute("role", "tab");
    b.setAttribute("aria-selected", t.id === tab);
    b.onclick = () => { tab = t.id; renderTabs(); renderPanel(); };
    nav.append(b);
  });
}

function renderPanel() {
  const p = $("panel");
  p.innerHTML = "";
  const t = TABS.find((x) => x.id === tab);
  if (t.custom) return t.custom(p);
  t.groups.forEach(([title, paths]) => {
    const g = document.createElement("div");
    g.className = "group";
    g.innerHTML = `<h3>${title}</h3>`;
    paths.forEach((path) => g.append(control(path)));
    p.append(g);
  });
}

// ---- profiles & debug -----------------------------------------------------------

async function refreshProfiles() {
  const { profiles } = await api("profiles");
  const sel = $("profile-select");
  sel.length = 1;
  profiles.forEach((n) => sel.add(new Option(n, n)));
  return profiles;
}

async function renderProfiles(p) {
  p.innerHTML = `<div class="group"><h3>Save current settings</h3>
    <div class="row"><input id="pname" type="text" placeholder="e.g. Film, Game, Daytime TV"><div class="ctl"><button class="btn" id="psave">Save as profile</button></div></div>
    <p class="note">Profiles hold picture settings only; input and output choices stay as they are.</p></div>
    <div class="group"><h3>Profiles</h3><div class="list" id="plist"></div></div>`;
  $("psave").onclick = async () => {
    const n = $("pname").value.trim();
    if (!n) return;
    try { await api("profiles/" + encodeURIComponent(n), { method: "POST" }); toast("Saved " + n); renderProfiles(p); }
    catch (e) { toast(e.message); }
  };
  const list = $("plist");
  const names = await refreshProfiles();
  if (!names.length) list.innerHTML = `<p class="note">No profiles yet.</p>`;
  names.forEach((n) => {
    const it = document.createElement("div");
    it.className = "item";
    it.innerHTML = `<span>${n}</span><button class="btn">Load</button><button class="btn ghost">Delete</button>`;
    const [load, del] = it.querySelectorAll("button");
    load.onclick = async () => { settings = await api(`profiles/${encodeURIComponent(n)}/load`, { method: "POST" }); toast("Loaded " + n); };
    del.onclick = async () => { await api("profiles/" + encodeURIComponent(n), { method: "DELETE" }); renderProfiles(p); };
    list.append(it);
  });
}

function renderDebug(p) {
  const b = (status && status.bypass) || {};
  p.innerHTML = `<div class="group"><h3>Bypass a stage</h3>
      ${["tonemap", "interp", "warp", "lut"].map((k) => `<div class="row"><span class="name">${{ tonemap: "Tone mapping", interp: "Interpolation", warp: "Geometry / NLS", lut: "3D LUT" }[k]}</span><div class="ctl"><label class="switch"><input type="checkbox" data-k="${k}" ${b[k] ? "checked" : ""}><span></span></label></div></div>`).join("")}
    </div>
    <div class="group"><h3>Freeze &amp; step</h3>
      <div class="row"><span class="name">Hold the picture</span><div class="ctl"><button class="btn ghost" id="frz">Freeze</button><button class="btn ghost" id="stp">Step</button></div></div>
    </div>
    <div class="group"><h3>Frame trace</h3>
      <div class="row"><input id="tpath" type="text" value="/tmp/kestrel-trace.jsonl"><div class="ctl"><button class="btn ghost" id="tstart">Start</button><button class="btn ghost" id="tstop">Stop</button></div></div>
    </div>
    <div class="group"><h3>Save a frame (PFM)</h3>
      <div class="row"><span class="name">Stage</span><div class="ctl">${["working", "flow", "synth", "final"].map((s) => `<button class="btn ghost" data-tap="${s}">${s}</button>`).join("")}</div></div>
      <p class="note">Written next to the engine, in /tmp, as /tmp/kestrel-&lt;stage&gt;.pfm.</p>
    </div>
    <div class="group"><h3>Timings (ms per frame)</h3><table class="timings" id="tim"></table></div>`;
  p.querySelectorAll("input[data-k]").forEach((i) => (i.onchange = () => api("debug/bypass", { method: "POST", body: { [i.dataset.k]: i.checked } }).catch((e) => toast(e.message))));
  $("frz").onclick = () => api("debug/freeze", { method: "POST", body: { on: !(status && status.frozen) } });
  $("stp").onclick = () => api("debug/step", { method: "POST", body: { n: 1 } });
  $("tstart").onclick = () => api("debug/trace", { method: "POST", body: { path: $("tpath").value } }).then(() => toast("Tracing")).catch((e) => toast(e.message));
  $("tstop").onclick = () => api("debug/trace", { method: "POST", body: { path: "" } }).then(() => toast("Trace stopped"));
  p.querySelectorAll("[data-tap]").forEach((x) => (x.onclick = () => api("debug/tap", { method: "POST", body: { stage: x.dataset.tap } }).then((r) => toast("Saving " + r.path)).catch((e) => toast(e.message))));
  updateTimings();
}

function updateTimings() {
  const t = $("tim");
  if (!t || !status) return;
  const ms = status.timings_ms;
  t.innerHTML = Object.keys(ms).map((k) => `<tr><td>${k}</td><td>${ms[k].toFixed(2)}</td></tr>`).join("");
}

// ---- live status ----------------------------------------------------------------

function nits(v) { return v >= 1000 ? (v / 1000).toFixed(1) + "k" : v >= 10 ? v.toFixed(0) : v.toFixed(1); }

async function pollStatus() {
  try {
    status = await api("status");
    $("conn").classList.add("ok");
    const s = status.source, o = status.output, c = status.counters, tn = status.tone;
    $("s-in").textContent = s.height ? `${s.height}p` : "–";
    $("s-in2").textContent = s.height ? `${s.fps.toFixed(3)} fps · ${s.hdr ? "HDR" : "SDR"}${s.audio ? " · audio" : ""}` : "no source";
    $("s-out").textContent = o.height ? `${o.height}p` : "–";
    $("s-out2").textContent = `${o.refresh.toFixed(3)} Hz · ${(settings.display || {}).output || ""}`.replace(/_/g, " ");
    $("k-peak").textContent = nits(tn.frame_peak_nits) + " nits";
    $("k-target").textContent = nits(tn.target_peak_nits) + " nits";
    $("k-avg").textContent = (tn.avg_pq * 100).toFixed(1) + "% PQ";
    $("k-cuts").textContent = c.scene_cuts;
    $("k-aspect").textContent = status.aspect.ratio.toFixed(2) + ":1" + (status.aspect.subtitles ? " · subs" : "");
    $("k-synth").textContent = c.synthesized;
    $("k-late").textContent = `${c.flow_late} / ${c.dropped}`;
    $("k-clock").textContent = status.clock.mode + (status.clock.mode === "live" ? ` ${status.clock.drift_ppm.toFixed(0)} ppm` : "");
    history.push({ t: performance.now() / 1000, peak: tn.frame_peak_nits, target: tn.target_peak_nits, cut: tn.scene_cut });
    while (history.length && history[history.length - 1].t - history[0].t > 20) history.shift();
    drawHist(status.histogram, tn.target_peak_nits);
    drawHistory();
    updateTimings();
  } catch (e) {
    $("conn").classList.remove("ok");
  }
}

async function pollScopes() {
  try {
    const s = await api("scopes");
    if (s.preview) $("preview").src = s.preview.src;
    if (s.curve) drawCurve(s.curve);
    if (s.waveform) drawWaveform(s.waveform, s.curve && s.curve.target_peak_nits);
  } catch (e) { /* engine not running */ }
}

// ---- graphs ----------------------------------------------------------------------

const css = (v) => getComputedStyle(document.documentElement).getPropertyValue(v).trim();
function pq(n) { // nits -> PQ signal
  const m1 = 2610 / 16384, m2 = 2523 / 4096 * 128, c1 = 3424 / 4096, c2 = 2413 / 4096 * 32, c3 = 2392 / 4096 * 32;
  const y = Math.pow(Math.max(n, 0) / 10000, m1);
  return Math.pow((c1 + c2 * y) / (1 + c3 * y), m2);
}
function setup(cv) {
  const ctx = cv.getContext("2d");
  ctx.clearRect(0, 0, cv.width, cv.height);
  ctx.font = "11px system-ui";
  return ctx;
}
const PAD = { l: 38, r: 10, t: 10, b: 22 };

function drawCurve(c) {
  const cv = $("curve"), ctx = setup(cv), W = cv.width - PAD.l - PAD.r, H = cv.height - PAD.t - PAD.b;
  const ymax = c.display_peak_nits * 1.25, xl = Math.log10(0.01), xh = Math.log10(10000), yl = Math.log10(0.01), yh = Math.log10(ymax);
  const X = (v) => PAD.l + (Math.log10(Math.max(v, 0.01)) - xl) / (xh - xl) * W;
  const Y = (v) => PAD.t + H - (Math.log10(Math.max(v, 0.01)) - yl) / (yh - yl) * H;
  ctx.strokeStyle = css("--line"); ctx.fillStyle = css("--ink3");
  [0.1, 1, 10, 100, 1000, 10000].forEach((v) => { ctx.beginPath(); ctx.moveTo(X(v), PAD.t); ctx.lineTo(X(v), PAD.t + H); ctx.stroke(); ctx.fillText(nits(v), X(v) - 10, cv.height - 6); });
  [0.1, 1, 10, 100].filter((v) => v < ymax).concat([c.display_peak_nits]).forEach((v) => { ctx.beginPath(); ctx.moveTo(PAD.l, Y(v)); ctx.lineTo(PAD.l + W, Y(v)); ctx.stroke(); ctx.fillText(nits(v), 4, Y(v) + 4); });
  // as mastered (1:1)
  ctx.setLineDash([4, 4]); ctx.strokeStyle = css("--ink3");
  ctx.beginPath(); ctx.moveTo(X(0.01), Y(0.01)); ctx.lineTo(X(ymax), Y(ymax)); ctx.stroke();
  // target peak
  ctx.strokeStyle = css("--warn");
  ctx.beginPath(); ctx.moveTo(X(c.target_peak_nits), PAD.t); ctx.lineTo(X(c.target_peak_nits), PAD.t + H); ctx.stroke();
  ctx.setLineDash([]);
  // curve
  ctx.strokeStyle = css("--accent"); ctx.lineWidth = 2.5;
  ctx.beginPath();
  c.in_nits.forEach((x, i) => (i ? ctx.lineTo(X(x), Y(c.out_nits[i])) : ctx.moveTo(X(x), Y(c.out_nits[i]))));
  ctx.stroke(); ctx.lineWidth = 1;
  $("curve-note").textContent = `fitted to ${nits(c.target_peak_nits)} → ${nits(c.display_peak_nits)} nits`;
}

const NIT_TICKS = [0.1, 1, 10, 100, 1000, 10000];
function drawHist(hist, target) {
  const cv = $("hist"), ctx = setup(cv), W = cv.width - PAD.l - PAD.r, H = cv.height - PAD.t - PAD.b;
  if (!hist || !hist.length) return;
  const mx = Math.max(...hist.slice(1), 1);
  const bw = W / hist.length;
  hist.forEach((v, i) => {
    if (!v) return;
    const h = Math.log1p(v) / Math.log1p(mx) * H;
    ctx.fillStyle = (i + 0.5) / hist.length > pq(target) ? css("--warn") : css("--accent2");
    ctx.fillRect(PAD.l + i * bw, PAD.t + H - h, Math.max(bw - 1, 1), h);
  });
  ctx.fillStyle = css("--ink3");
  NIT_TICKS.forEach((v) => ctx.fillText(nits(v), PAD.l + pq(v) * W - 8, cv.height - 6));
}

function drawHistory() {
  const cv = $("history"), ctx = setup(cv), W = cv.width - PAD.l - PAD.r, H = cv.height - PAD.t - PAD.b;
  if (history.length < 2) return;
  const t1 = history[history.length - 1].t, t0 = t1 - 20, yl = 1, yh = 4;
  const X = (t) => PAD.l + (t - t0) / 20 * W;
  const Y = (v) => PAD.t + H - (Math.log10(Math.max(v, 10)) - yl) / (yh - yl) * H;
  ctx.strokeStyle = css("--line"); ctx.fillStyle = css("--ink3");
  [10, 100, 1000, 10000].forEach((v) => { ctx.beginPath(); ctx.moveTo(PAD.l, Y(v)); ctx.lineTo(PAD.l + W, Y(v)); ctx.stroke(); ctx.fillText(nits(v), 4, Y(v) + 4); });
  history.forEach((h) => { if (h.cut) { ctx.fillStyle = css("--bad"); ctx.fillRect(X(h.t) - 1, PAD.t, 2, H); } });
  const line = (key, color, w) => {
    ctx.strokeStyle = color; ctx.lineWidth = w; ctx.beginPath();
    history.forEach((h, i) => (i ? ctx.lineTo(X(h.t), Y(h[key])) : ctx.moveTo(X(h.t), Y(h[key]))));
    ctx.stroke(); ctx.lineWidth = 1;
  };
  line("peak", css("--ink3"), 1);
  line("target", css("--accent"), 2);
}

function drawWaveform(wf, target) {
  const cv = $("waveform"), ctx = setup(cv);
  const W = cv.width - PAD.l - PAD.r, H = cv.height - PAD.t - PAD.b;
  ctx.fillStyle = "#05070a"; ctx.fillRect(PAD.l, PAD.t, W, H);
  const img = ctx.createImageData(wf.columns, wf.levels);
  for (let l = 0; l < wf.levels; l++)
    for (let c = 0; c < wf.columns; c++) {
      const v = wf.data[l * wf.columns + c], o = ((wf.levels - 1 - l) * wf.columns + c) * 4;
      img.data[o] = v * 0.31; img.data[o + 1] = v * 0.76; img.data[o + 2] = v * 0.69; img.data[o + 3] = v ? 255 : 0;
    }
  const tmp = document.createElement("canvas");
  tmp.width = wf.columns; tmp.height = wf.levels;
  tmp.getContext("2d").putImageData(img, 0, 0);
  ctx.imageSmoothingEnabled = true;
  ctx.drawImage(tmp, PAD.l, PAD.t, W, H);
  ctx.fillStyle = css("--ink3"); ctx.strokeStyle = css("--line");
  NIT_TICKS.forEach((v) => { const y = PAD.t + H - pq(v) * H; ctx.beginPath(); ctx.moveTo(PAD.l, y); ctx.lineTo(PAD.l + W, y); ctx.stroke(); ctx.fillText(nits(v), 4, y + 4); });
  if (target) {
    ctx.strokeStyle = css("--warn"); ctx.setLineDash([4, 4]);
    const y = PAD.t + H - pq(target) * H;
    ctx.beginPath(); ctx.moveTo(PAD.l, y); ctx.lineTo(PAD.l + W, y); ctx.stroke(); ctx.setLineDash([]);
  }
}

// ---- start ----------------------------------------------------------------------

async function start() {
  renderTabs();
  $("save-btn").onclick = () => api("save", { method: "POST" }).then(() => toast("Settings saved")).catch((e) => toast(e.message));
  $("profile-select").onchange = async (e) => {
    if (!e.target.value) return;
    settings = await api(`profiles/${encodeURIComponent(e.target.value)}/load`, { method: "POST" });
    toast("Loaded " + e.target.value);
    renderPanel();
    e.target.value = "";
  };
  for (;;) {
    try {
      [schema, settings] = await Promise.all([api("schema"), api("settings")]);
      break;
    } catch (e) {
      $("conn").classList.remove("ok");
      await new Promise((r) => setTimeout(r, 1500));
    }
  }
  renderPanel();
  refreshProfiles().catch(() => {});
  setInterval(pollStatus, 250);
  setInterval(pollScopes, 500);
}
start();
