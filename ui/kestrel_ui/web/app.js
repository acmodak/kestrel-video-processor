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
  ]},
  { id: "geometry", title: "Geometry", custom: renderGeometry },
  { id: "projector", title: "Projector", custom: renderProjector },
  { id: "room", title: "Room", custom: renderRoom },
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
    ["Language", ["audio.languages"]],
  ]},
  { id: "subs", title: "Subtitles", custom: renderSubtitles },
  { id: "cal", title: "Calibration", custom: renderCalibration },
  { id: "input", title: "Input", groups: [
    ["Source", ["input.source", "input.path", "input.loop", "input.hwdec", "input.decklink_device"]],
    ["Latency", ["input.game_mode"]],
  ], extra: renderRemote },
  { id: "patterns", title: "Patterns", custom: renderPatterns },
  { id: "profiles", title: "Profiles & backups", custom: renderProfiles },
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
  "geometry.barrel_k2": ["Corner distortion", "Second lens term: fixes the far corners once the edges are straight"],
  "geometry.lens_center_y": ["Lens centre height", "Move the distortion centre up (−) or down (+) for a shifted lens"],
  "geometry.curve_edge_height": ["Curved screen: edge height", "+ makes the picture taller at the sides"],
  "geometry.curve_smile": ["Curved screen: bend", "+ bends horizontal lines down at the sides"],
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
  "calibration.enabled": ["Use 3D LUT", "Correct the output with the calibration LUT below"],
  "calibration.lut3d_path": ["LUT for SDR", "Also used for HDR10 when that has none"],
  "calibration.lut3d_path_hdr": ["LUT for HDR10", "Used when Display → Signal sent is hdr10"],
  "calibration.generator": ["Pattern generator", "resolve: Calman, ColourSpace, HCFR and DisplayCAL send patches over the network"],
  "calibration.generator_host": ["Calibration computer", "IP address of the computer running the calibration software"],
  "calibration.generator_port": ["Port", "20002 unless the software says otherwise"],
  "calibration.lut_on_patterns": ["Apply the LUT to patches", "Off to measure and make a LUT; on to check one"],
  "input.source": ["Source"], "input.path": ["File"], "input.decklink_device": ["DeckLink device"],
  "input.loop": ["Loop file"],
  "input.hwdec": ["Hardware decoding", "Auto tries the Nvidia decoder first, then falls back to the CPU"],
  "audio.device": ["Audio device", "ALSA name of the HDMI output, e.g. hdmi:CARD=NVidia,DEV=0 (aplay -L lists them)"],
  "audio.passthrough": ["Bitstream", "Send Dolby / DTS untouched for the receiver to decode (Atmos, DTS:X)"],
  "audio.delay_ms": ["Lip sync", "Positive values delay the sound"],
  "projector.type": ["Projector", "JVC D-ILA (installation memories) or Sony (picture positions)"],
  "projector.host": ["Address", "The projector's IP address on your network"],
  "projector.port": ["Port", "0 uses the maker's default (JVC 20554, Sony 53484)"],
  "projector.password": ["Password / community", "JVC: network password, if set (2021 and later models). Sony: PJ Talk community, SONY unless changed"],
  "projector.follow": ["Move the lens", "Film: only to a wider shape within a film. Always: every change. Off: never"],
  "projector.hold_seconds": ["Wait before moving", "A new shape must last this long (seconds)"],
  "projector.memory_narrow": ["Memory for 16:9 and 1.85", "Shapes narrower than 1.9; 0 leaves the lens alone"],
  "projector.memory_medium": ["Memory for 2.00 to 2.20", "0 uses the scope memory"],
  "projector.memory_wide": ["Memory for scope (2.2 and wider)", "2.35, 2.39, 2.40 films"],
  "audio.languages": ["Preferred languages", "In order, e.g. en, ja. Empty: the film's default track"],
  "input.game_mode": ["Game mode", "No look-ahead or interpolation, lowest delay. Auto: on for capture above 30 fps"],
  "subtitles.mode": ["Show subtitles", "Auto: only forced ones when you understand the audio, full ones when you don't"],
  "subtitles.languages": ["Preferred languages", "In order, e.g. en, fr"],
  "subtitles.scale": ["Size", "Relative to the size the subtitles were made with"],
  "subtitles.nits": ["Brightness", "Nits for white text; lower is easier on the eyes in a dark room"],
  "subtitles.placement": ["Keep inside", "The picture, or the whole screen (on a 16:9 screen, scope films then get subtitles in the bar below)"],
  "subtitles.margin": ["Bottom gap", "Distance from the bottom of that area"],
  "input.pattern": ["Pattern"],
  "input.pattern_signal": ["Signal", "SDR (BT.709) or HDR10 (PQ, BT.2020), like a test disc of that kind"],
  "input.pattern_level": ["Level", "% of signal, for the window and full-field patterns"],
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
  if (geo.G && path.startsWith("geometry.")) { geo.G[path.slice(9)] = value; drawGeo(); }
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
  if (t.extra) t.extra(p);
}

// A remote for the on-screen menu (also the way to reach it with the direct
// display output, which has no keyboard of its own).
function renderRemote(p) {
  const b = (k, label, cls = "") => `<button class="btn ghost ${cls}" data-key="${k}">${label}</button>`;
  p.insertAdjacentHTML("beforeend", `<div class="group"><h3>Remote</h3>
    <div class="remote">
      <div>${b("menu", "Menu")}${b("info", "Info")}</div>
      <div>${b("up", "↑")}</div>
      <div>${b("left", "←")}${b("ok", "OK", "ok")}${b("right", "→")}</div>
      <div>${b("down", "↓")}</div>
      <div>${b("back", "Back")}</div>
    </div>
    <p class="note">Works the on-screen menu on the projector while a film plays. With the menu closed, the arrows seek, OK pauses and Back stops, as on a real remote.</p></div>`);
  p.querySelectorAll("[data-key]").forEach((x) => (x.onclick = () => api("key/" + x.dataset.key, { method: "POST" }).catch((e) => toast(e.message))));
}

// ---- geometry editor --------------------------------------------------------------
// Mirrors the engine's model (src/geometry/warp_map.cpp) so the mesh drawn here is
// the shape the picture takes on the screen. Lens distortion is not drawn.

const K8 = [[0, 0], [0.5, 0], [1, 0], [1, 0.5], [1, 1], [0.5, 1], [0, 1], [0, 0.5]];
const K8_NAMES = ["Top left", "Top centre", "Top right", "Right centre", "Bottom right", "Bottom centre", "Bottom left", "Left centre"];
const GRID_SIZES = [[0, 0], [3, 3], [5, 3], [5, 5], [9, 5], [9, 9], [17, 9], [17, 17]];
const CONV_SIZES = [[0, 0], [3, 3], [5, 3], [5, 5], [9, 5], [9, 9]];
const geo = { G: null, mode: "keystone", sel: -1, step: 1, magnify: 1, drag: null, zone: -1 };

function shape8(xi, eta) {
  return K8.map(([px, py]) => {
    const a = px * 2 - 1, b = py * 2 - 1;
    if (a && b) return 0.25 * (1 + xi * a) * (1 + eta * b) * (xi * a + eta * b - 1);
    if (!a) return 0.5 * (1 - xi * xi) * (1 + eta * b);
    return 0.5 * (1 + xi * a) * (1 - eta * eta);
  });
}
function catmull(p0, p1, p2, p3, t) {
  const t2 = t * t, t3 = t2 * t;
  return 0.5 * (2 * p1 + (p2 - p0) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t2 + (3 * p1 - p0 - 3 * p2 + p3) * t3);
}
function gridOff(G, x, y) {
  const C = G.grid_cols, R = G.grid_rows, g = G.grid;
  if (C < 2 || R < 2 || !g || g.length !== R) return [0, 0];
  const gx = Math.min(Math.max(x, 0), 1) * (C - 1), gy = Math.min(Math.max(y, 0), 1) * (R - 1);
  const ix = Math.min(Math.floor(gx), C - 2), iy = Math.min(Math.floor(gy), R - 2);
  const fx = gx - ix, fy = gy - iy;
  const raw = (i, j, c) => g[j][i][c];
  const ex = (i, j, c) => (i < 0 ? 2 * raw(0, j, c) - raw(1, j, c) : i >= C ? 2 * raw(C - 1, j, c) - raw(C - 2, j, c) : raw(i, j, c));
  const at = (i, j, c) => (j < 0 ? 2 * ex(i, 0, c) - ex(i, 1, c) : j >= R ? 2 * ex(i, R - 1, c) - ex(i, R - 2, c) : ex(i, j, c));
  return [0, 1].map((c) => {
    const rows = [0, 1, 2, 3].map((k) => { const j = iy - 1 + k; return catmull(at(ix - 1, j, c), at(ix, j, c), at(ix + 1, j, c), at(ix + 2, j, c), fx); });
    return catmull(rows[0], rows[1], rows[2], rows[3], fy);
  });
}
// Where picture position (x, y) lands on the screen.
function geoForward(G, x, y, mag = 1) {
  if (!G.enabled) return [x, y];
  const N = shape8(x * 2 - 1, y * 2 - 1);
  let dx = 0, dy = 0;
  N.forEach((n, i) => { dx += n * G.points[i][0]; dy += n * G.points[i][1]; });
  const [gx, gy] = gridOff(G, x, y);
  const u = 2 * x - 1, v = 2 * y - 1;
  dx += gx;
  dy += gy + 0.5 * G.curve_edge_height * v * u * u + G.curve_smile * u * u;
  return [x + dx * mag, y + dy * mag];
}

function outSize() {
  const o = status && status.output;
  if (o && o.width && o.height) return [o.width, o.height];
  const d = settings.display || {};
  return [d.width || 3840, d.height || 2160];
}
// Control points of the current mode: nominal position and the offset array they edit.
function geoHandles() {
  const G = geo.G;
  if (geo.mode === "keystone") return K8.map((n, i) => ({ n, off: G.points[i], name: K8_NAMES[i], focus: i }));
  if (geo.mode === "grid" && G.grid_cols >= 2) {
    const out = [];
    for (let j = 0; j < G.grid_rows; j++)
      for (let i = 0; i < G.grid_cols; i++)
        out.push({ n: [i / (G.grid_cols - 1), j / (G.grid_rows - 1)], off: G.grid[j][i], name: `Row ${j + 1}, column ${i + 1}`, focus: 100 + j * G.grid_cols + i });
    return out;
  }
  return [];
}
function geoSend(paths) {
  const G = geo.G, patch = { geometry: {} };
  paths.forEach((k) => (patch.geometry[k] = G[k]));
  clearTimeout(geoSend.h);
  geoSend.pending = Object.assign(geoSend.pending || {}, patch.geometry);
  geoSend.h = setTimeout(async () => {
    const body = { geometry: geoSend.pending };
    geoSend.pending = null;
    try { settings = await api("settings", { method: "POST", body }); } catch (e) { toast(e.message); }
  }, 60);
}
async function geoPatch(g) { // immediate, and take the engine's answer (e.g. a resampled grid)
  try {
    settings = await api("settings", { method: "POST", body: { geometry: g } });
    geo.G = JSON.parse(JSON.stringify(settings.geometry));
  } catch (e) { toast(e.message); }
}
// k: index (wraps around), or null to deselect.
function geoSelect(k) {
  const hs = geoHandles();
  geo.sel = k === null || !hs.length ? -1 : ((k % hs.length) + hs.length) % hs.length;
  geo.G.pattern_focus = geo.sel >= 0 ? hs[geo.sel].focus : -1;
  geoSend(["pattern_focus"]);
  drawGeo();
}
function geoNudge(dxPx, dyPx) {
  const hs = geoHandles();
  if (geo.sel < 0 || !hs[geo.sel]) return;
  const [W, H] = outSize(), off = hs[geo.sel].off;
  const lim = geo.mode === "grid" ? 0.1 : 0.25;
  off[0] = Math.max(-lim, Math.min(lim, off[0] + dxPx / W));
  off[1] = Math.max(-lim, Math.min(lim, off[1] + dyPx / H));
  geoSend([geo.mode === "grid" ? "grid" : "points"]);
  drawGeo();
}

const GEO_PAD = 0.07; // margin around the raster in the editor
function geoXY(cv, p) {
  const w = cv.width, h = cv.height, iw = w * (1 - 2 * GEO_PAD), ih = h * (1 - 2 * GEO_PAD);
  return [w * GEO_PAD + p[0] * iw, h * GEO_PAD + p[1] * ih];
}

function drawGeo() {
  const cv = $("geo-canvas");
  if (!cv || !geo.G) return;
  const ctx = cv.getContext("2d"), G = geo.G, mag = geo.magnify;
  ctx.clearRect(0, 0, cv.width, cv.height);
  // The output raster (where the projector can draw).
  const [x0, y0] = geoXY(cv, [0, 0]), [x1, y1] = geoXY(cv, [1, 1]);
  ctx.fillStyle = "#05070a"; ctx.fillRect(x0, y0, x1 - x0, y1 - y0);
  ctx.setLineDash([5, 5]); ctx.strokeStyle = css("--ink3"); ctx.strokeRect(x0, y0, x1 - x0, y1 - y0); ctx.setLineDash([]);
  // The picture's shape: a 16 x 9 mesh pushed through the correction.
  const line = (pts, color, w) => {
    ctx.strokeStyle = color; ctx.lineWidth = w; ctx.beginPath();
    pts.forEach((p, i) => { const [x, y] = geoXY(cv, geoForward(G, p[0], p[1], mag)); i ? ctx.lineTo(x, y) : ctx.moveTo(x, y); });
    ctx.stroke(); ctx.lineWidth = 1;
  };
  const S = 48;
  for (let i = 0; i <= 16; i++) {
    const t = i / 16, edge = i === 0 || i === 16, mid = i === 8;
    line(Array.from({ length: S + 1 }, (_, k) => [t, k / S]), edge || mid ? css("--ink2") : css("--line"), edge ? 2 : 1);
  }
  for (let j = 0; j <= 9; j++) {
    const t = j / 9, edge = j === 0 || j === 9;
    line(Array.from({ length: S + 1 }, (_, k) => [k / S, t]), edge ? css("--ink2") : css("--line"), edge ? 2 : 1);
  }
  line(Array.from({ length: S + 1 }, (_, k) => [k / S, 0.5]), css("--ink2"), 1);
  // Handles.
  geoHandles().forEach((h, i) => {
    const [x, y] = geoXY(cv, geoForward(G, h.n[0], h.n[1], mag));
    const sel = i === geo.sel;
    ctx.fillStyle = sel ? css("--warn") : css("--accent");
    ctx.beginPath(); ctx.arc(x, y, sel ? 8 : (geo.mode === "grid" ? 4.5 : 6.5), 0, Math.PI * 2); ctx.fill();
    if (sel) { ctx.strokeStyle = css("--warn"); ctx.beginPath(); ctx.arc(x, y, 14, 0, Math.PI * 2); ctx.stroke(); }
  });
  // Read-out.
  const hs = geoHandles(), ro = $("geo-readout");
  if (ro) {
    const [W, H] = outSize();
    if (geo.sel >= 0 && hs[geo.sel]) {
      const h = hs[geo.sel];
      ro.innerHTML = `<b>${h.name}</b> · ${(h.off[0] * W).toFixed(1)} px across, ${(h.off[1] * H).toFixed(1)} px down`;
    } else ro.textContent = hs.length ? "Click a point to select it, then drag it or use the arrow keys." : "Choose a grid size to add fine-warp points.";
  }
}

function geoPick(cv, ev) {
  const r = cv.getBoundingClientRect(), sx = cv.width / r.width, sy = cv.height / r.height;
  const mx = (ev.clientX - r.left) * sx, my = (ev.clientY - r.top) * sy;
  let best = -1, bd = 18 * sx;
  geoHandles().forEach((h, i) => {
    const [x, y] = geoXY(cv, geoForward(geo.G, h.n[0], h.n[1], geo.magnify));
    const d = Math.hypot(x - mx, y - my);
    if (d < bd) { bd = d; best = i; }
  });
  return { best, mx, my, sx };
}

function resetButton(label, fn, confirmText = "Click again to reset") {
  const b = document.createElement("button");
  b.className = "btn ghost"; b.textContent = label;
  b.onclick = () => {
    if (b.dataset.armed) { delete b.dataset.armed; b.textContent = label; fn(); return; }
    b.dataset.armed = "1"; b.textContent = confirmText;
    setTimeout(() => { delete b.dataset.armed; b.textContent = label; }, 3000);
  };
  return b;
}

function renderGeometry(p) {
  geo.G = JSON.parse(JSON.stringify(settings.geometry || {}));
  const G = geo.G;
  if (!["keystone", "grid", "convergence"].includes(geo.mode)) geo.mode = "keystone";
  geo.sel = -1;
  const sizeIdx = Math.max(0, GRID_SIZES.findIndex(([c, r]) => c === G.grid_cols && r === G.grid_rows));
  p.innerHTML = `
    <div class="group"><h3>Correction</h3>
      <div class="row"><div><span class="name">Geometry correction</span><span class="help">Everything on this page; off shows the picture unwarped</span></div>
        <div class="ctl"><label class="switch"><input type="checkbox" id="geo-on" ${G.enabled ? "checked" : ""}><span></span></label></div></div>
      <div class="row"><div><span class="name">Pattern on the screen</span><span class="help">Drawn through the correction, in place of the picture</span></div>
        <div class="ctl seg" id="geo-pattern">${["off", "grid", "points", "convergence"].map((m) => `<button data-v="${m}" aria-pressed="${G.pattern === m}">${m[0].toUpperCase() + m.slice(1)}</button>`).join("")}</div></div>
    </div>
    <div class="group"><h3>Points</h3>
      <div class="seg wide" id="geo-mode">${[["keystone", "Keystone (8 points)"], ["grid", "Fine grid"], ["convergence", "Convergence"]].map(([m, t]) => `<button data-v="${m}" aria-pressed="${geo.mode === m}">${t}</button>`).join("")}</div>
      <div id="geo-edit"></div>
    </div>
    <div class="group" id="geo-lens"><h3>Lens</h3></div>
    <div class="group" id="geo-curve"><h3>Curved screen</h3></div>
    <div class="group"><h3>Reset</h3><div class="ctl left" id="geo-resets"></div>
      <p class="note">Nothing here is kept after a restart until you press Save (top right). Patterns are never saved.</p></div>`;

  $("geo-on").onchange = (e) => { G.enabled = e.target.checked; geoSend(["enabled"]); drawGeo(); };
  p.querySelectorAll("#geo-pattern button").forEach((b) => (b.onclick = () => {
    G.pattern = b.dataset.v; geoSend(["pattern"]);
    p.querySelectorAll("#geo-pattern button").forEach((x) => x.setAttribute("aria-pressed", x === b));
  }));
  p.querySelectorAll("#geo-mode button").forEach((b) => (b.onclick = () => {
    geo.mode = b.dataset.v; geo.sel = -1; G.pattern_focus = -1; geoSend(["pattern_focus"]);
    p.querySelectorAll("#geo-mode button").forEach((x) => x.setAttribute("aria-pressed", x === b));
    renderGeoEdit(sizeIdx);
  }));
  ["geometry.barrel", "geometry.barrel_k2", "geometry.lens_center_y"].forEach((k) => $("geo-lens").append(control(k)));
  ["geometry.curve_edge_height", "geometry.curve_smile"].forEach((k) => $("geo-curve").append(control(k)));
  const rs = $("geo-resets");
  rs.append(resetButton("Keystone", () => geoPatch({ points: K8.map(() => [0, 0]) }).then(() => renderGeometry(p))));
  rs.append(resetButton("Fine grid", () => geoPatch({ grid: (G.grid || []).map((r) => r.map(() => [0, 0])) }).then(() => renderGeometry(p))));
  rs.append(resetButton("Everything", () => geoPatch({ points: K8.map(() => [0, 0]), grid_cols: 0, grid_rows: 0, grid: [],
    barrel: 0, barrel_k2: 0, lens_center_y: 0, curve_edge_height: 0, curve_smile: 0, red_x: 0, red_y: 0, blue_x: 0, blue_y: 0,
    conv_cols: 0, conv_rows: 0, conv: [] }).then(() => renderGeometry(p))));
  renderGeoEdit(sizeIdx);
}

function renderGeoEdit(sizeIdx) {
  const box = $("geo-edit"), G = geo.G;
  if (geo.mode === "convergence") {
    const row = (k, name, help) => `<div class="row"><div><span class="name">${name}</span><span class="help">${help}</span></div><div class="ctl">
        <button class="btn ghost" data-k="${k}" data-d="-0.25">−</button><input type="number" step="0.05" min="-4" max="4" value="${fmt(G[k])}" data-n="${k}"><button class="btn ghost" data-k="${k}" data-d="0.25">+</button></div></div>`;
    box.innerHTML = `<p class="note">Shifts red and blue against green, in output pixels (quarter-pixel steps). Use the <b>convergence</b> pattern and stand close to the screen: adjust until the white lines show no coloured fringe.</p>
      ${row("red_x", "Red across", "+ moves red to the right")}${row("red_y", "Red up / down", "+ moves red down")}
      ${row("blue_x", "Blue across", "+ moves blue to the right")}${row("blue_y", "Blue up / down", "+ moves blue down")}
      <h3 class="sub">Zones</h3>
      <p class="note">For panels that converge differently across the screen: extra shifts at points spread over the screen, blended between them and added to the shifts above. Set the whole picture first, then the zones that still show fringes.</p>
      <div class="row"><div><span class="name">Zone points</span><span class="help">Columns × rows. Changing the size keeps the shifts already set.</span></div>
        <div class="ctl"><select id="conv-size">${CONV_SIZES.map(([c, r], i) => `<option value="${i}" ${c === G.conv_cols && r === G.conv_rows ? "selected" : ""}>${c ? `${c} × ${r}` : "Off"}</option>`).join("")}</select></div></div>
      <div id="conv-zone"></div>`;
    box.querySelectorAll("button[data-k]").forEach((b) => (b.onclick = () => {
      const k = b.dataset.k; G[k] = Math.max(-4, Math.min(4, Math.round((G[k] + +b.dataset.d) * 100) / 100));
      box.querySelector(`input[data-n="${k}"]`).value = fmt(G[k]); geoSend([k]);
    }));
    box.querySelectorAll("input[data-n]").forEach((i) => (i.onchange = () => { G[i.dataset.n] = Math.max(-4, Math.min(4, +i.value)); geoSend([i.dataset.n]); }));
    $("conv-size").onchange = async (e) => {
      const [c, r] = CONV_SIZES[+e.target.value];
      await geoPatch({ conv_cols: c, conv_rows: r });
      geo.zone = c ? Math.floor((c * r) / 2) : -1;
      renderGeoEdit(sizeIdx);
    };
    renderConvZone();
    return;
  }
  box.innerHTML = `
    ${geo.mode === "grid" ? `<div class="row"><div><span class="name">Grid points</span><span class="help">Columns × rows, spread over the whole screen. Changing the size keeps the shape.</span></div>
      <div class="ctl"><select id="geo-size">${GRID_SIZES.map(([c, r], i) => `<option value="${i}" ${i === sizeIdx ? "selected" : ""}>${c ? `${c} × ${r}` : "Off"}</option>`).join("")}</select></div></div>` : ""}
    <canvas id="geo-canvas" class="geo" width="960" height="560" tabindex="0" aria-label="Geometry editor: click a point, drag it or use the arrow keys"></canvas>
    <div class="geo-bar"><span id="geo-readout" class="note"></span>
      <label class="note">Step <select id="geo-step">${[0.25, 0.5, 1, 4, 16].map((s) => `<option ${s === geo.step ? "selected" : ""}>${s}</option>`).join("")}</select> px</label>
      <label class="note">Magnify <select id="geo-mag">${[1, 2, 4, 8].map((s) => `<option ${s === geo.magnify ? "selected" : ""}>${s}</option>`).join("")}</select>×</label></div>
    <div class="geo-pad">
      <button class="btn ghost" data-n="prev" title="Previous point ( [ )">‹</button>
      <button class="btn ghost" data-dx="-1" title="Left">←</button><button class="btn ghost" data-dy="-1" title="Up">↑</button>
      <button class="btn ghost" data-dy="1" title="Down">↓</button><button class="btn ghost" data-dx="1" title="Right">→</button>
      <button class="btn ghost" data-n="next" title="Next point ( ] )">›</button>
      <button class="btn ghost" data-n="zero" title="Put this point back ( 0 )">Centre point</button>
    </div>
    <p class="note">Keys (with the editor focused): arrows move the point by one step, Shift × 4; <b>[</b> <b>]</b> or Tab pick the previous / next point; <b>0</b> puts it back; Esc deselects.</p>`;

  const sizeSel = $("geo-size");
  if (sizeSel) sizeSel.onchange = async () => {
    const [c, r] = GRID_SIZES[+sizeSel.value];
    await geoPatch({ grid_cols: c, grid_rows: r });
    geo.sel = -1; renderGeoEdit(+sizeSel.value);
  };
  $("geo-step").onchange = (e) => (geo.step = +e.target.value);
  $("geo-mag").onchange = (e) => { geo.magnify = +e.target.value; drawGeo(); };
  const cv = $("geo-canvas");
  box.querySelectorAll(".geo-pad button").forEach((b) => (b.onclick = () => {
    if (b.dataset.n === "prev") return geoSelect(geo.sel < 0 ? -1 : geo.sel - 1);
    if (b.dataset.n === "next") return geoSelect(geo.sel + 1);
    if (b.dataset.n === "zero") return geoZero();
    geoNudge((+b.dataset.dx || 0) * geo.step, (+b.dataset.dy || 0) * geo.step);
  }));
  cv.onpointerdown = (ev) => {
    const { best, mx, my } = geoPick(cv, ev);
    cv.focus();
    if (best < 0) return;
    if (best !== geo.sel) geoSelect(best);
    geo.drag = { mx, my };
    cv.setPointerCapture(ev.pointerId);
  };
  cv.onpointermove = (ev) => {
    if (!geo.drag) return;
    const r = cv.getBoundingClientRect(), sx = cv.width / r.width, sy = cv.height / r.height;
    const mx = (ev.clientX - r.left) * sx, my = (ev.clientY - r.top) * sy;
    const [W, H] = outSize(), iw = cv.width * (1 - 2 * GEO_PAD), ih = cv.height * (1 - 2 * GEO_PAD);
    geoNudge((mx - geo.drag.mx) / iw / geo.magnify * W, (my - geo.drag.my) / ih / geo.magnify * H);
    geo.drag = { mx, my };
  };
  cv.onpointerup = cv.onpointercancel = () => (geo.drag = null);
  cv.onkeydown = (ev) => {
    const m = ev.shiftKey ? 4 : 1, s = geo.step * m;
    const k = { ArrowLeft: [-s, 0], ArrowRight: [s, 0], ArrowUp: [0, -s], ArrowDown: [0, s] }[ev.key];
    if (k) { geoNudge(k[0], k[1]); ev.preventDefault(); return; }
    if (ev.key === "]" || (ev.key === "Tab" && !ev.shiftKey)) { geoSelect(geo.sel + 1); ev.preventDefault(); }
    else if (ev.key === "[" || (ev.key === "Tab" && ev.shiftKey)) { geoSelect(geo.sel < 0 ? -1 : geo.sel - 1); ev.preventDefault(); }
    else if (ev.key === "0") geoZero();
    else if (ev.key === "Escape") geoSelect(null);
  };
  drawGeo();
}

// The selected convergence zone point: a map of the points and its four shifts.
function renderConvZone() {
  const box = $("conv-zone"), G = geo.G, C = G.conv_cols, R = G.conv_rows;
  if (!box) return;
  if (!(C >= 2 && R >= 2) || !G.conv || G.conv.length !== R) { box.innerHTML = ""; return; }
  if (geo.zone < 0 || geo.zone >= C * R) geo.zone = Math.floor((C * R) / 2);
  const k = geo.zone, z = G.conv[Math.floor(k / C)][k % C];
  const names = ["Red across", "Red up / down", "Blue across", "Blue up / down"];
  box.innerHTML = `<canvas id="conv-map" class="geo" width="480" height="270" aria-label="Convergence zone points: click one to adjust it"></canvas>
    <p class="note"><b>Row ${Math.floor(k / C) + 1}, column ${(k % C) + 1}</b> · marked with a ring in the convergence pattern</p>
    ${names.map((n, i) => `<div class="row"><span class="name">${n}</span><div class="ctl">
      <button class="btn ghost" data-i="${i}" data-d="-0.25">−</button><input type="number" step="0.05" min="-4" max="4" value="${fmt(z[i])}" data-zi="${i}"><button class="btn ghost" data-i="${i}" data-d="0.25">+</button></div></div>`).join("")}
    <div class="ctl left" id="conv-resets"></div>`;
  const send = () => { geoSend(["conv"]); drawConvMap(); };
  box.querySelectorAll("button[data-i]").forEach((b) => (b.onclick = () => {
    const i = +b.dataset.i; z[i] = Math.max(-4, Math.min(4, Math.round((z[i] + +b.dataset.d) * 100) / 100));
    box.querySelector(`input[data-zi="${i}"]`).value = fmt(z[i]); send();
  }));
  box.querySelectorAll("input[data-zi]").forEach((inp) => (inp.onchange = () => { z[+inp.dataset.zi] = Math.max(-4, Math.min(4, +inp.value)); send(); }));
  $("conv-resets").append(resetButton("This point", () => { z.fill(0); renderConvZone(); send(); }));
  $("conv-resets").append(resetButton("All zones", () => { G.conv.forEach((r) => r.forEach((p) => p.fill(0))); renderConvZone(); send(); }));
  const cv = $("conv-map");
  cv.onpointerdown = (ev) => {
    const r = cv.getBoundingClientRect(), mx = (ev.clientX - r.left) * cv.width / r.width, my = (ev.clientY - r.top) * cv.height / r.height;
    let best = -1, bd = 1e9;
    for (let j = 0; j < R; j++) for (let i = 0; i < C; i++) {
      const [x, y] = geoXY(cv, [i / (C - 1), j / (R - 1)]), d = Math.hypot(x - mx, y - my);
      if (d < bd) { bd = d; best = j * C + i; }
    }
    geo.zone = best; selectZone(); renderConvZone();
  };
  selectZone();
  drawConvMap();
}
function selectZone() {
  geo.G.pattern_focus = 1000 + geo.zone;
  geoSend(["pattern_focus"]);
}
function drawConvMap() {
  const cv = $("conv-map"), G = geo.G, C = G.conv_cols, R = G.conv_rows;
  if (!cv) return;
  const ctx = cv.getContext("2d");
  ctx.clearRect(0, 0, cv.width, cv.height);
  const [x0, y0] = geoXY(cv, [0, 0]), [x1, y1] = geoXY(cv, [1, 1]);
  ctx.fillStyle = "#05070a"; ctx.fillRect(x0, y0, x1 - x0, y1 - y0);
  ctx.strokeStyle = css("--line"); ctx.strokeRect(x0, y0, x1 - x0, y1 - y0);
  const S = 16; // drawn length per pixel of convergence (exaggerated)
  for (let j = 0; j < R; j++) for (let i = 0; i < C; i++) {
    const [x, y] = geoXY(cv, [i / (C - 1), j / (R - 1)]), z = G.conv[j][i], sel = j * C + i === geo.zone;
    ctx.fillStyle = sel ? css("--warn") : css("--ink3");
    ctx.beginPath(); ctx.arc(x, y, sel ? 6 : 3.5, 0, Math.PI * 2); ctx.fill();
    [[0, "#e5484d"], [2, "#3e8ef7"]].forEach(([o, col]) => {
      if (!z[o] && !z[o + 1]) return;
      ctx.strokeStyle = col; ctx.lineWidth = 3; ctx.beginPath(); ctx.moveTo(x, y); ctx.lineTo(x + z[o] * S, y + z[o + 1] * S); ctx.stroke(); ctx.lineWidth = 1;
    });
  }
}

function geoZero() {
  const hs = geoHandles();
  if (geo.sel < 0 || !hs[geo.sel]) return;
  hs[geo.sel].off[0] = 0; hs[geo.sel].off[1] = 0;
  geoSend([geo.mode === "grid" ? "grid" : "points"]);
  drawGeo();
}

// ---- calibration -------------------------------------------------------------------

async function renderCalibration(p) {
  let luts = { dir: "", luts: [] };
  try { luts = await api("luts"); } catch (e) { /* older server */ }
  const c = settings.calibration || {};
  const opt = (v, label, sel) => `<option value="${v.replace(/"/g, "&quot;")}" ${sel ? "selected" : ""}>${label}</option>`;
  const lutSelect = (key, emptyLabel) => {
    const cur = c[key] || "";
    const known = luts.luts.some((l) => l.path === cur);
    return `<select data-lut="${key}">${opt("", emptyLabel, !cur)}${luts.luts.map((l) => opt(l.path, `${l.name}${l.points ? " (" + l.points + "³)" : ""}`, l.path === cur)).join("")}${cur && !known ? opt(cur, cur, true) : ""}</select>`;
  };
  p.innerHTML = `<div class="group"><h3>3D LUT</h3></div>`;
  const g = p.querySelector(".group");
  g.append(control("calibration.enabled"));
  g.insertAdjacentHTML("beforeend", `
    <div class="row"><div><span class="name">LUT for SDR</span><span class="help">Also used for HDR10 when that has none</span></div><div class="ctl">${lutSelect("lut3d_path", "None")}</div></div>
    <div class="row"><div><span class="name">LUT for HDR10</span><span class="help">Used when Display → Signal sent is hdr10</span></div><div class="ctl">${lutSelect("lut3d_path_hdr", "Same as SDR")}</div></div>
    <div class="row"><div><span class="name">Add a LUT</span><span class="help">A 3D .cube from Calman, ColourSpace, DisplayCAL…</span></div>
      <div class="ctl"><input type="file" id="lut-file" accept=".cube"><button class="btn" id="lut-up">Upload</button></div></div>
    <div class="list" id="lut-list">${luts.luts.length ? luts.luts.map((l) => `<div class="item"><span>${l.name} <small class="note">${l.points ? l.points + "³ · " : ""}${(l.bytes / 1e6).toFixed(1)} MB</small></span><button class="btn ghost" data-del="${encodeURIComponent(l.name)}">Delete</button></div>`).join("") : `<p class="note">No LUTs on the box yet.</p>`}</div>`);
  g.querySelectorAll("[data-lut]").forEach((s) => (s.onchange = () => change("calibration." + s.dataset.lut, s.value)));
  $("lut-up").onclick = async () => {
    const f = $("lut-file").files[0];
    if (!f) return toast("Choose a .cube file first");
    try {
      const r = await fetch("/api/luts/" + encodeURIComponent(f.name), { method: "POST", body: f });
      const j = await r.json();
      if (!r.ok) throw new Error(j.error || r.statusText);
      toast(`Added ${j.name} (${j.points}³)`);
      renderPanel();
    } catch (e) { toast(e.message); }
  };
  g.querySelectorAll("[data-del]").forEach((b) => (b.onclick = async () => {
    try { await api("luts/" + b.dataset.del, { method: "DELETE" }); renderPanel(); } catch (e) { toast(e.message); }
  }));

  const gen = document.createElement("div");
  gen.className = "group";
  gen.innerHTML = `<h3>Pattern generator</h3>`;
  ["calibration.generator", "calibration.generator_host", "calibration.generator_port", "calibration.lut_on_patterns"].forEach((k) => gen.append(control(k)));
  gen.insertAdjacentHTML("beforeend", `<div class="row"><span class="name">Status</span><div class="ctl"><span id="gen-state" class="note"></span></div></div>
    <p class="note">While the generator is on, the film pauses and the screen shows only the patches the software sends, exactly as sent (no tone mapping, scaling, geometry or subtitles). It is never saved as on: after a restart the box plays films again. See docs/calibration.md for each program's set-up.</p>`);
  p.append(gen);
  updateGenState();
}

function updateGenState() {
  const el = $("gen-state");
  if (!el || !status || !status.calibration) return;
  const c = status.calibration;
  if (c.generator === "off") { el.textContent = "Off"; return; }
  const pt = c.patch ? ` · last patch ${c.patch.rgb.join(", ")} (${c.patch.bits}-bit), ${Math.round(c.patch.window[2] * c.patch.window[3] * 100)}% window` : "";
  el.textContent = c.connected ? `Connected · ${c.patches} patches${pt}` : (c.error || "Connecting…");
}

// ---- projector ----------------------------------------------------------------------

// Picture modes per content type. JVC codes from its external command
// specification (Picture Mode, PM PM); Sony preset numbers depend on the model.
const JVC_MODES = [["", "Leave as it is"], ["00", "Film"], ["01", "Cinema"], ["03", "Natural"], ["04", "HDR10"],
  ["0B", "Frame Adapt HDR"], ["0C", "User 1"], ["0D", "User 2"], ["0E", "User 3"], ["0F", "User 4"], ["10", "User 5"],
  ["11", "User 6"], ["14", "HLG"]];

function renderPictureModes(p) {
  const pj = settings.projector || {};
  const g = document.createElement("div");
  g.className = "group";
  g.innerHTML = `<h3>Picture mode</h3>`;
  if (pj.type !== "jvc" && pj.type !== "sony") {
    g.insertAdjacentHTML("beforeend", `<p class="note">Choose a JVC or Sony projector above to switch its picture mode with the content.</p>`);
    p.insertBefore(g, p.lastElementChild);
    return;
  }
  const row = (key, name, help) => {
    const v = pj[key] || "";
    const ctl = pj.type === "jvc"
      ? `<select data-pm="${key}">${JVC_MODES.concat(JVC_MODES.some(([c]) => c === v) ? [] : [[v, "Code " + v]]).map(([c, n]) => `<option value="${c}" ${c === v ? "selected" : ""}>${n}${c ? ` (${c})` : ""}</option>`).join("")}</select>`
      : `<input type="text" inputmode="numeric" placeholder="leave as it is" value="${v}" data-pm="${key}">`;
    return `<div class="row"><div><span class="name">${name}</span><span class="help">${help}</span></div>
      <div class="ctl">${ctl}<button class="btn ghost" data-pmtest="${key}">Send now</button></div></div>`;
  };
  g.insertAdjacentHTML("beforeend", row("picture_mode_sdr", "For SDR films and sources", "Sent when the content becomes SDR") +
    row("picture_mode_hdr", "For HDR films and sources", "Sent when the content becomes HDR. Kestrel already tone maps HDR, so this is usually a calibrated SDR/BT.2020 mode, not the projector's own HDR mode") +
    `<p class="note">${pj.type === "jvc" ? "JVC modes from its control specification; not every model has every mode." : "Sony Calib. Preset numbers depend on the model: e.g. 0 Cinema Film 1, 1 Cinema Film 2, then the others in menu order. Check your projector's protocol manual."} Sent when the content changes between SDR and HDR, and when you change the choice here.</p>`);
  g.querySelectorAll("[data-pm]").forEach((el) => (el.onchange = () => change("projector." + el.dataset.pm, el.value.trim())));
  g.querySelectorAll("[data-pmtest]").forEach((b) => (b.onclick = async () => {
    const code = (g.querySelector(`[data-pm="${b.dataset.pmtest}"]`).value || "").trim();
    if (!code) return toast("Choose a mode first");
    try {
      await api("projector", { method: "POST", body: { picture_mode: code } });
      toast("Sent picture mode " + code);
      setTimeout(async () => {
        const r = await api("projector", { method: "POST", body: { memory: 0 } });
        toast(r.error ? "Projector: " + r.error : "Picture mode " + r.picture_mode + " set");
      }, 2000);
    } catch (e) { toast(e.message); }
  }));
  p.insertBefore(g, p.lastElementChild);
}

// ---- room control ---------------------------------------------------------------------

const EVENT_NAMES = { hdr: "Content", aspect: "Film shape", playback: "Playback", input: "Input", game: "Game mode" };
const VALUE_NAMES = { hdr: "HDR", sdr: "SDR", narrow: "narrow (16:9, 1.85)", medium: "medium (2.00 to 2.20)", wide: "scope (2.2 and wider)",
  playing: "playing", paused: "paused", ended: "ended", idle: "idle", file: "file", decklink: "capture", patterns: "patterns",
  testpattern: "test pattern", on: "on", off: "off" };
const room = { cfg: null, edit: -1 };

async function renderRoom(p) {
  let R;
  try { R = await api("room"); } catch (e) { p.innerHTML = `<p class="note">${e.message}</p>`; return; }
  room.cfg = R.config; room.events = R.events;
  const A = R.automation || {};
  const now = Object.entries(R.state).map(([k, v]) => `<span class="chip"><small>${EVENT_NAMES[k]}</small> ${v ? VALUE_NAMES[v] || v : "–"}</span>`).join("");
  p.innerHTML = `<div class="group"><h3>Now</h3><div class="chips" id="room-now">${now}</div></div>
    <div class="group"><h3>Triggers</h3>
      <p class="note">Send a message to another device when something changes: screen masking, a receiver or processor, lights, a control system. Triggers are kept at once (no Save needed) and are part of backups.</p>
      <div class="list" id="trig-list"></div>
      <div class="ctl left"><button class="btn" id="trig-add">Add a trigger</button></div>
      <div id="trig-edit"></div>
    </div>
    <div class="group"><h3>Automation server</h3>
      <div class="row"><div><span class="name">Accept control connections</span><span class="help">A plain text protocol over TCP for Control4, Crestron, Savant, RTI, Home Assistant and scripts (docs/automation.md)</span></div>
        <div class="ctl"><label class="switch"><input type="checkbox" id="au-on" ${room.cfg.automation.enabled ? "checked" : ""}><span></span></label></div></div>
      <div class="row"><div><span class="name">Port</span><span class="help">${A.running ? `Listening on port ${A.port} · ${A.clients} connected` : A.error ? "Not running: " + A.error : "Not running"}</span></div>
        <div class="ctl"><input type="number" min="1024" max="65535" id="au-port" value="${room.cfg.automation.port}"></div></div>
      <p class="note">Anyone on your network can connect, as with the web UI. Keep the box on a trusted network.</p>
    </div>`;
  const saveCfg = async () => {
    try { const r = await api("room", { method: "POST", body: room.cfg }); room.cfg = r.config; renderRoom(p); }
    catch (e) { toast(e.message); renderRoom(p); }
  };
  $("au-on").onchange = (e) => { room.cfg.automation.enabled = e.target.checked; saveCfg(); };
  $("au-port").onchange = (e) => { room.cfg.automation.port = +e.target.value; saveCfg(); };
  $("trig-add").onclick = () => editTrigger(p, -1, saveCfg);
  const list = $("trig-list");
  if (!room.cfg.triggers.length) list.innerHTML = `<p class="note">No triggers yet.</p>`;
  room.cfg.triggers.forEach((t, i) => {
    const a = t.action, res = R.results[String(i)];
    const what = a.type === "http" ? `${a.method} ${a.url}` : `${a.type.toUpperCase()} ${a.host}:${a.port} "${a.data}"`;
    const it = document.createElement("div");
    it.className = "item";
    it.innerHTML = `<label class="switch"><input type="checkbox" ${t.enabled ? "checked" : ""}><span></span></label>
      <span><b>${esc(t.name || "Trigger " + (i + 1))}</b><br><small>When ${EVENT_NAMES[t.on].toLowerCase()} ${t.is ? "becomes " + (VALUE_NAMES[t.is] || t.is) : "changes"}${t.delay ? `, after ${t.delay} s` : ""}: ${esc(what)}${res ? ` · ${res.at} ${res.error ? "failed: " + esc(res.error) : "sent"}` : ""}</small></span>
      <button class="btn ghost" data-a="test">Test</button><button class="btn ghost" data-a="edit">Edit</button><button class="btn ghost" data-a="del">Delete</button>`;
    it.querySelector("input").onchange = (e) => { t.enabled = e.target.checked; saveCfg(); };
    it.querySelector('[data-a="test"]').onclick = async () => {
      const r = await api(`room/test/${i}`, { method: "POST" }).catch((e) => ({ error: e.message }));
      toast(r.error ? "Failed: " + r.error : "Sent"); renderRoom(p);
    };
    it.querySelector('[data-a="edit"]').onclick = () => editTrigger(p, i, saveCfg);
    it.querySelector('[data-a="del"]').onclick = () => { room.cfg.triggers.splice(i, 1); saveCfg(); };
    list.append(it);
  });
}

// Keep the "Now" line live while the Room tab is open.
async function updateRoomNow() {
  const el = $("room-now");
  if (!el || updateRoomNow.busy) return;
  updateRoomNow.busy = true;
  try {
    const R = await api("room");
    el.innerHTML = Object.entries(R.state).map(([k, v]) => `<span class="chip"><small>${EVENT_NAMES[k]}</small> ${v ? VALUE_NAMES[v] || v : "–"}</span>`).join("");
  } catch (e) { /* engine restarting */ }
  updateRoomNow.busy = false;
}

const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]);

function editTrigger(p, i, saveCfg) {
  const t = i >= 0 ? JSON.parse(JSON.stringify(room.cfg.triggers[i]))
    : { name: "", enabled: true, on: "aspect", is: "wide", delay: 0, action: { type: "tcp", host: "", port: 23, data: "" } };
  const box = $("trig-edit");
  const draw = () => {
    const a = t.action;
    box.innerHTML = `<div class="card sub-card">
      <div class="row"><span class="name">Name</span><div class="ctl"><input type="text" id="te-name" value="${esc(t.name)}" placeholder="e.g. Masking to scope"></div></div>
      <div class="row"><span class="name">When</span><div class="ctl">
        <select id="te-on">${Object.keys(room.events).map((k) => `<option value="${k}" ${k === t.on ? "selected" : ""}>${EVENT_NAMES[k]}</option>`).join("")}</select>
        <select id="te-is"><option value="">changes (any value)</option>${room.events[t.on].map((v) => `<option value="${v}" ${v === t.is ? "selected" : ""}>becomes ${VALUE_NAMES[v] || v}</option>`).join("")}</select></div></div>
      <div class="row"><span class="name">Wait first</span><div class="ctl"><input type="number" min="0" max="60" step="0.5" id="te-delay" value="${t.delay}"> s</div></div>
      <div class="row"><span class="name">Send</span><div class="ctl"><select id="te-type">${["tcp", "udp", "http"].map((x) => `<option value="${x}" ${x === a.type ? "selected" : ""}>${x === "http" ? "HTTP request" : x.toUpperCase() + " message"}</option>`).join("")}</select></div></div>
      ${a.type === "http" ? `
      <div class="row"><span class="name">Request</span><div class="ctl"><select id="te-method">${["GET", "POST", "PUT"].map((m) => `<option ${m === a.method ? "selected" : ""}>${m}</option>`).join("")}</select><input type="text" id="te-url" value="${esc(a.url || "")}" placeholder="http://controller/scene?mode={aspect}"></div></div>
      <div class="row"><span class="name">Body</span><div class="ctl"><input type="text" id="te-body" value="${esc(a.body || "")}" placeholder="(POST / PUT only)"></div></div>` : `
      <div class="row"><span class="name">To</span><div class="ctl"><input type="text" id="te-host" value="${esc(a.host || "")}" placeholder="IP address or name"><input type="number" id="te-port" min="1" max="65535" value="${a.port || 23}"></div></div>
      <div class="row"><div><span class="name">Message</span><span class="help">Escapes: \\r \\n \\t \\xHH. Fields: {aspect} {ratio} {hdr} {playback} {input} {game} {width} {height} {fps}</span></div><div class="ctl"><input type="text" id="te-data" value="${esc(a.data || "")}" placeholder="e.g. MASK 2.40\\r"></div></div>`}
      <div class="ctl left"><button class="btn" id="te-save">${i >= 0 ? "Save trigger" : "Add trigger"}</button><button class="btn ghost" id="te-cancel">Cancel</button></div></div>`;
    const read = () => {
      t.name = $("te-name").value; t.on = $("te-on").value; t.is = $("te-is").value; t.delay = +$("te-delay").value || 0;
      if ($("te-url")) Object.assign(t.action, { method: $("te-method").value, url: $("te-url").value.trim(), body: $("te-body").value });
      if ($("te-host")) Object.assign(t.action, { host: $("te-host").value.trim(), port: +$("te-port").value, data: $("te-data").value });
    };
    $("te-on").onchange = () => { read(); t.is = ""; draw(); };
    $("te-type").onchange = (e) => {
      read();
      t.action = e.target.value === "http" ? { type: "http", method: "GET", url: "", body: "" }
        : { type: e.target.value, host: t.action.host || "", port: t.action.port || 23, data: t.action.data || "" };
      draw();
    };
    $("te-cancel").onclick = () => (box.innerHTML = "");
    $("te-save").onclick = () => {
      read();
      if (i >= 0) room.cfg.triggers[i] = t; else room.cfg.triggers.push(t);
      box.innerHTML = "";
      saveCfg();
    };
  };
  draw();
  box.scrollIntoView({ block: "nearest" });
}

function renderProjector(p) {
  [["Connection", ["projector.type", "projector.host", "projector.port", "projector.password"]],
   ["Lens memories", ["projector.memory_narrow", "projector.memory_medium", "projector.memory_wide", "projector.follow", "projector.hold_seconds"]]].forEach(([title, paths]) => {
    const g = document.createElement("div");
    g.className = "group";
    g.innerHTML = `<h3>${title}</h3>`;
    paths.forEach((k) => g.append(control(k)));
    p.append(g);
  });
  const st = (status && status.projector) || {};
  p.insertAdjacentHTML("beforeend", `<div class="group"><h3>Test</h3>
    <div class="row"><div><span class="name">Recall a memory now</span><span class="help" id="pj-state">${st.error ? "Last attempt: " + st.error : st.memory ? "Last recalled: memory " + st.memory : "Nothing sent yet"}</span></div>
      <div class="ctl">${[1, 2, 3, 4, 5].map((n) => `<button class="btn ghost" data-mem="${n}">${n}</button>`).join("")}</div></div>
    <p class="note">JVC: memories 1–10 are the projector's Installation (lens) memories. Sony: 1 = 1.85:1, 2 = 2.35:1, 3 onwards = Custom 1, 2, 3. Save each lens setting on the projector first. Kestrel waits for the shape to settle, and in Film mode never moves the lens back to a narrower memory until the next film, so IMAX sections and studio logos don't swing it around.</p></div>`);
  renderPictureModes(p);
  p.querySelectorAll("[data-mem]").forEach((b) => (b.onclick = async () => {
    try {
      await api("projector", { method: "POST", body: { memory: +b.dataset.mem } });
      toast("Sent memory " + b.dataset.mem);
      setTimeout(async () => {
        const r = await api("projector", { method: "POST", body: { memory: 0 } });
        const el = $("pj-state");
        if (el) el.textContent = r.error ? "Last attempt: " + r.error : "Last recalled: memory " + r.memory;
      }, 1500);
    } catch (e) { toast(e.message); }
  }));
}

// ---- subtitles & tracks -------------------------------------------------------------

function trackLabel(t, audio) {
  const lang = t.lang ? t.lang.toUpperCase() : "Unknown language";
  const bits = [lang, t.codec];
  if (audio && t.channels) bits.push(t.channels === 8 ? "7.1" : t.channels === 6 ? "5.1" : t.channels + " ch");
  if (t.forced) bits.push("forced");
  if (t.sdh) bits.push("SDH");
  if (t.external) bits.push("file");
  if (t.default) bits.push("default");
  if (t.title) bits.push(t.title);
  return bits.join(" · ");
}
let tracksSig = "";

function renderSubtitles(p) {
  const tr = (status && status.tracks) || {};
  tracksSig = JSON.stringify(tr);
  const playing = tr.audio !== undefined;
  const a = settings.audio || {}, s = settings.subtitles || {};
  const opt = (v, label, sel) => `<option value="${v}" ${sel ? "selected" : ""}>${label}</option>`;
  const audioCur = tr.audio_current, subCur = tr.subtitle_current;
  p.innerHTML = `<div class="group"><h3>This film</h3>
    ${playing ? `
    <div class="row"><div><span class="name">Audio track</span><span class="help">Now: ${(tr.audio.find((t) => t.id === audioCur) && trackLabel(tr.audio.find((t) => t.id === audioCur), true)) || "none"}</span></div>
      <div class="ctl"><select id="trk-a">${opt(-1, "Automatic (by language)", a.track === -1)}${tr.audio.map((t) => opt(t.id, trackLabel(t, true), a.track === t.id)).join("")}</select></div></div>
    <div class="row"><div><span class="name">Subtitle track</span><span class="help">Now: ${subCur >= 0 ? trackLabel(tr.subtitles.find((t) => t.id === subCur) || {}) : "none"}</span></div>
      <div class="ctl"><select id="trk-s">${opt(-1, "Automatic (by language)", s.track === -1)}${opt(-2, "Off", s.track === -2)}${tr.subtitles.map((t) => opt(t.id, trackLabel(t), s.track === t.id)).join("")}</select></div></div>
    <p class="note">Changing the audio track restarts the film from the same point (a short pause). Choices here last for this film only. On the remote: <b>S</b> or Subtitle cycles subtitles, <b>A</b> cycles audio.</p>`
    : `<p class="note">No film is playing. Track choices appear here while one plays.</p>`}
  </div>`;
  if (playing) {
    $("trk-a").onchange = (e) => change("audio.track", +e.target.value);
    $("trk-s").onchange = (e) => change("subtitles.track", +e.target.value);
  }
  [["Choosing", ["subtitles.mode", "subtitles.languages"]],
   ["Look", ["subtitles.scale", "subtitles.nits", "subtitles.placement", "subtitles.margin"]]].forEach(([title, paths]) => {
    const g = document.createElement("div");
    g.className = "group";
    g.innerHTML = `<h3>${title}</h3>`;
    paths.forEach((k) => g.append(control(k)));
    p.append(g);
  });
  p.insertAdjacentHTML("beforeend", `<p class="note">Subtitles are added after the picture is measured, so they never change the tone mapping. Text subtitles (SRT, ASS, WebVTT) and image subtitles (Blu-ray, DVD, DVB) are supported, and subtitle files next to the film (Film.en.srt, Film.en.forced.srt) are found automatically.</p>`);
}

function showUnsaved(on) {
  $("save-btn").classList.toggle("unsaved", on);
  $("save-btn").title = on ? "Changes not saved yet: Save keeps them after a restart" : "Keep these settings after a restart";
  $("revert-btn").hidden = !on;
}

// ---- set-up patterns ---------------------------------------------------------------

const PATTERNS = {
  black_clipping: ["Black clipping", "Bars from 56 to 92 on black (64). Raise the display's brightness until 68 just shows, then lower it until 64 and below disappear."],
  white_clipping: ["White clipping", "Bars from 920 to 1016 on white (940). Lower contrast until the bars above 940 stay visible, or as far as the display allows."],
  grey_steps: ["Grey steps", "0 to 100 % in 5 % steps: each step should be distinct and neutral grey (no colour tint)."],
  grey_ramp: ["Grey ramp", "Smooth ramp (top) and the shadows 0 to 20 % stretched out (bottom): look for bands or steps."],
  colour_bars: ["Colour bars", "75 % bars over 100 % bars: white, yellow, cyan, green, magenta, red, blue."],
  colour_saturation: ["Colour saturation", "Red, green, blue, cyan, magenta, yellow from 0 to 100 % saturation at 75 % level."],
  sharpness: ["Sharpness", "Line pairs 1 to 4 pixels wide and a 1-pixel checkerboard: lines should be crisp, without halos or missing lines."],
  framing: ["Framing", "1-pixel border at the very edge, lines at 2.5 % and 5 %, and a circle that should look round."],
  window: ["Window", "A 10 % window at the chosen level on black (for measuring or checking light output)."],
  full_field: ["Full field", "The whole screen at the chosen level (uniformity and colour of white)."],
  hdr_highlights: ["HDR highlights", "Boxes from 100 to 10,000 nits, each with a slightly brighter centre: where the centre disappears, highlights are clipped. Always HDR10."],
};

function renderPatterns(p) {
  const on = (settings.input || {}).source === "patterns";
  const cur = (settings.input || {}).pattern;
  p.innerHTML = `<div class="group"><h3>Set-up patterns</h3>
      <div class="row"><div><span class="name">Show patterns</span><span class="help">Replaces the picture; patterns go through tone mapping, the 3D LUT and geometry like a film</span></div>
        <div class="ctl"><label class="switch"><input type="checkbox" id="pat-on" ${on ? "checked" : ""}><span></span></label></div></div>
      <div class="list" id="pat-list"></div>
    </div><div class="group" id="pat-opts"><h3>Signal</h3></div>
    <p class="note">Patterns are drawn at the output size, one pattern pixel per output pixel. Black-bar detection and contrast recovery are off while a pattern is shown. Turning patterns off goes back to the previous input; a film that was playing must be started again.</p>`;
  $("pat-on").onchange = (e) => {
    if (e.target.checked) {
      renderPatterns.prev = (settings.input || {}).source !== "patterns" ? settings.input.source : renderPatterns.prev;
      change("input.source", "patterns");
    } else change("input.source", renderPatterns.prev && renderPatterns.prev !== "patterns" ? renderPatterns.prev : "idle");
  };
  const list = $("pat-list");
  Object.entries(PATTERNS).forEach(([k, [name, help]]) => {
    const it = document.createElement("div");
    it.className = "item";
    const showing = on && k === cur;
    it.innerHTML = `<span><b>${name}</b><br><small>${help}</small></span><button class="btn ${showing ? "" : "ghost"}">${showing ? "Showing" : "Show"}</button>`;
    it.querySelector("button").onclick = async () => {
      if ((settings.input || {}).source !== "patterns") renderPatterns.prev = settings.input.source;
      try { settings = await api("settings", { method: "POST", body: { input: { source: "patterns", pattern: k } } }); renderPatterns(p); }
      catch (e) { toast(e.message); }
    };
    list.append(it);
  });
  ["input.pattern_signal", "input.pattern_level"].forEach((k) => $("pat-opts").append(control(k)));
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
  p.innerHTML = `<div class="group" id="layers"></div><div class="group" id="backups"></div>
    <div class="group"><h3>Save current settings</h3>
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
  renderLayers(p);
  renderBackups(p);
}

// Readable names for the base comparison: the control's label, else its section.
const SECTION_NAMES = { tonemap: "Tone mapping", aspect: "Picture shape", geometry: "Geometry", scaling: "Scaling",
  interp: "Motion", display: "Display", audio: "Audio", subtitles: "Subtitles", calibration: "Calibration",
  projector: "Projector", output: "Output", server: "Server" };
const EXTRA_NAMES = { "geometry.red_x": "Convergence", "geometry.red_y": "Convergence", "geometry.blue_x": "Convergence",
  "geometry.blue_y": "Convergence", "geometry.conv": "Convergence zones", "geometry.conv_cols": "Convergence zones",
  "geometry.conv_rows": "Convergence zones", "geometry.grid": "Fine grid", "geometry.grid_cols": "Fine grid",
  "geometry.grid_rows": "Fine grid" };
const PRETTY = (path) => {
  const sec = SECTION_NAMES[path.split(".")[0]] || path.split(".")[0];
  if (EXTRA_NAMES[path]) return `${sec}: ${EXTRA_NAMES[path].toLowerCase()}`;
  const [n] = LABELS[path] || [path.split(".").pop().replace(/_/g, " ")];
  return `${sec}: ${n.toLowerCase()}`;
};

async function renderLayers(p) {
  const box = $("layers");
  if (!box) return;
  let L;
  try { L = await api("layers"); } catch (e) { box.innerHTML = `<p class="note">${e.message}</p>`; return; }
  showUnsaved(L.unsaved);
  const names = [...new Set(L.base_differs.map(PRETTY))];
  const diffs = names.slice(0, 10).join(", ") + (names.length > 10 ? ` and ${names.length - 10} more` : "");
  box.innerHTML = `<h3>Settings</h3>
    <div class="row"><div><span class="name">${L.unsaved ? "Changed since the last save" : "Saved"}</span><span class="help">Changes apply at once; Save keeps them after a restart, Revert undoes them</span></div>
      <div class="ctl"><button class="btn ghost" id="l-revert" ${L.unsaved ? "" : "disabled"}>Revert</button><button class="btn" id="l-save" ${L.unsaved ? "" : "disabled"}>Save</button></div></div>
    <div class="row"><div><span class="name">Base settings</span><span class="help">${L.base ? (L.base_differs.length ? `Now different in: ${diffs}` : "The current settings match the base") : "A reference to come back to, e.g. right after setting up and calibrating"}</span></div>
      <div class="ctl" id="l-base"></div></div>`;
  $("l-revert").onclick = async () => { settings = await api("revert", { method: "POST" }); toast("Back to the saved settings"); renderLayers(p); };
  $("l-save").onclick = async () => { await api("save", { method: "POST" }); toast("Settings saved"); renderLayers(p); };
  const b = $("l-base");
  if (L.base) {
    const r = document.createElement("button");
    r.className = "btn"; r.textContent = "Restore base"; r.disabled = !L.base_differs.length;
    r.onclick = async () => { settings = await api("base/restore", { method: "POST" }); toast("Base settings active (Save to keep them)"); renderLayers(p); };
    b.append(r);
  }
  b.append(resetButton(L.base ? "Replace base with current" : "Keep current as base", async () => {
    await api("base", { method: "POST" }); toast("Base settings kept"); renderLayers(p);
  }, "Click again to confirm"));
}

async function renderBackups(p) {
  const box = $("backups");
  if (!box) return;
  box.innerHTML = `<h3>Backups</h3>
    <p class="note">Saved settings, base settings and profiles. One is made each day when something changed; the newest 30 are kept. Calibration LUT files are not included.</p>
    <div class="ctl left"><button class="btn" id="bk-now">Back up now</button><label class="btn ghost">Upload a backup…<input type="file" id="bk-file" accept=".json,application/json" hidden></label></div>
    <div class="list" id="bk-list"></div>`;
  $("bk-now").onclick = async () => { try { await api("backups", { method: "POST" }); toast("Backed up"); renderBackups(p); } catch (e) { toast(e.message); } };
  $("bk-file").onchange = async (e) => {
    const f = e.target.files[0];
    if (!f) return;
    try { await api("backups/import", { method: "POST", body: JSON.parse(await f.text()) }); toast("Backup uploaded"); renderBackups(p); }
    catch (err) { toast(err.message); }
  };
  let list = [];
  try { ({ backups: list } = await api("backups")); } catch (e) { $("bk-list").innerHTML = `<p class="note">${e.message}</p>`; return; }
  if (!list.length) $("bk-list").innerHTML = `<p class="note">No backups yet.</p>`;
  list.forEach((b) => {
    const it = document.createElement("div");
    it.className = "item";
    it.innerHTML = `<span>${b.created.replace("T", " ")} <small>${(b.size / 1024).toFixed(0)} KB</small></span>
      <a class="btn ghost" href="/api/backups/${encodeURIComponent(b.name)}" download="${b.name}.json">Download</a>`;
    it.append(resetButton("Restore", async () => {
      try { settings = await api(`backups/${encodeURIComponent(b.name)}/restore`, { method: "POST" }); toast("Restored (Save to keep the settings)"); renderProfiles(p); }
      catch (e) { toast(e.message); }
    }, "Click again to restore"));
    const del = document.createElement("button");
    del.className = "btn ghost"; del.textContent = "Delete";
    del.onclick = async () => { await api("backups/" + encodeURIComponent(b.name), { method: "DELETE" }); renderBackups(p); };
    it.append(del);
    list.length && $("bk-list").append(it);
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
    showUnsaved(!!status.unsaved);
    $("k-clock").textContent = status.clock.mode + (status.clock.mode === "live" ? ` ${status.clock.drift_ppm.toFixed(0)} ppm` : "");
    history.push({ t: performance.now() / 1000, peak: tn.frame_peak_nits, target: tn.target_peak_nits, cut: tn.scene_cut });
    while (history.length && history[history.length - 1].t - history[0].t > 20) history.shift();
    if (tab === "cal") updateGenState();
    if (tab === "room" && (pollStatus.n = (pollStatus.n || 0) + 1) % 4 === 0) updateRoomNow();
    if (tab === "subs" && JSON.stringify(status.tracks || {}) !== tracksSig && !document.activeElement.closest("#panel select, #panel input")) renderPanel();
    drawHist(status.histogram, tn.target_peak_nits);
    drawHistory();
    updateTimings();
  } catch (e) {
    $("conn").classList.remove("ok");
  }
}

async function pollScopes() {
  try {
    const s = await api(scopesQuery());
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

// Waveform choices, remembered in this browser.
const wfOpt = (() => {
  const d = { mode: "max", scale: "source", colour: false, gain: 1 };
  try { return Object.assign(d, JSON.parse(localStorage.getItem("kestrel.waveform") || "{}")); } catch (e) { return d; }
})();
function saveWfOpt() { try { localStorage.setItem("kestrel.waveform", JSON.stringify(wfOpt)); } catch (e) { /* private mode */ } }
function setupWaveformControls() {
  const seg = $("wf-mode");
  const sync = () => {
    seg.querySelectorAll("button").forEach((b) => b.setAttribute("aria-pressed", b.dataset.v === wfOpt.mode));
    $("wf-scale").value = wfOpt.scale;
    $("wf-colour").checked = wfOpt.colour;
    $("wf-colour").disabled = wfOpt.mode === "rgb" || wfOpt.mode === "parade";
    $("wf-gain").value = wfOpt.gain;
  };
  seg.querySelectorAll("button").forEach((b) => (b.onclick = () => { wfOpt.mode = b.dataset.v; saveWfOpt(); sync(); pollScopes(); }));
  $("wf-scale").onchange = (e) => { wfOpt.scale = e.target.value; saveWfOpt(); pollScopes(); };
  $("wf-colour").onchange = (e) => { wfOpt.colour = e.target.checked; saveWfOpt(); pollScopes(); };
  $("wf-gain").oninput = (e) => { wfOpt.gain = +e.target.value; saveWfOpt(); if (lastWf) drawWaveform(lastWf.wf, lastWf.target); };
  sync();
}
function scopesQuery() {
  return `scopes?waveform=${wfOpt.mode}&scale=${wfOpt.scale}&colour=${wfOpt.colour ? 1 : 0}`;
}
const b64 = (s) => Uint8Array.from(atob(s), (c) => c.charCodeAt(0));
let lastWf = null;

function wfLevel(n, top) { return pq(Math.max(n, 0)) / pq(top); } // PQ-spaced axis, 0..1

function drawWaveform(wf, target) {
  lastWf = { wf, target };
  const cv = $("waveform"), ctx = setup(cv);
  const P = { l: 52, r: 56, t: 26, b: 12 };
  const W = cv.width - P.l - P.r, H = cv.height - P.t - P.b;
  const C = wf.columns, L = wf.levels, top = wf.top_nits, gain = wfOpt.gain;
  // Densities lifted (gamma 0.6) so a few pixels still show; the slider scales them.
  const lift = new Float32Array(256).map((_, i) => Math.pow(i / 255, 0.6) * 255);
  const tr = wf.traces.map((t) => b64(t).map((v) => lift[v])), col = wf.colour ? b64(wf.colour) : null;
  const parade = wf.mode === "parade";
  const iw = parade ? C * 3 : C;
  ctx.fillStyle = "#05070a"; ctx.fillRect(P.l, P.t, W, H);
  const img = ctx.createImageData(iw, L);
  const put = (x, l, r, g, b) => {
    const o = ((L - 1 - l) * iw + x) * 4;
    img.data[o] = Math.min(255, img.data[o] + r); img.data[o + 1] = Math.min(255, img.data[o + 1] + g);
    img.data[o + 2] = Math.min(255, img.data[o + 2] + b); img.data[o + 3] = 255;
  };
  const RGB = [[235, 72, 60], [95, 235, 95], [70, 110, 245]];
  for (let l = 0; l < L; l++)
    for (let c = 0; c < C; c++) {
      const i = l * C + c;
      if (wf.mode === "rgb") {
        // Additive: where traces meet they mix to yellow, cyan, magenta, white.
        const v = tr.map((t) => Math.min(255, t[i] * gain));
        if (v[0] || v[1] || v[2]) put(c, l, v[0], v[1], v[2]);
      } else if (parade) {
        tr.forEach((t, k) => { const v = Math.min(1, t[i] * gain / 255); if (v) put(k * C + c, l, RGB[k][0] * v, RGB[k][1] * v, RGB[k][2] * v); });
      } else {
        const v = Math.min(1, tr[0][i] * gain / 255);
        if (!v) continue;
        if (col) put(c, l, col[i * 3] * v, col[i * 3 + 1] * v, col[i * 3 + 2] * v);
        else put(c, l, 255 * 0.42 * v + 40 * v, 255 * 0.8 * v, 255 * 0.74 * v);
      }
    }
  const tmp = document.createElement("canvas");
  tmp.width = iw; tmp.height = L;
  tmp.getContext("2d").putImageData(img, 0, 0);
  ctx.imageSmoothingEnabled = true;
  ctx.drawImage(tmp, P.l, P.t, W, H);

  // Axis: nits on the right; on the display scale, % of the display's peak on the left.
  const Y = (n) => P.t + H - wfLevel(n, top) * H;
  ctx.font = "17px system-ui"; ctx.strokeStyle = "rgba(255,255,255,0.10)"; ctx.fillStyle = css("--ink3");
  const ticks = [0.1, 1, 10, 100, 1000, 10000].filter((v) => v < top * 0.97);
  ticks.forEach((v) => { const y = Y(v); ctx.beginPath(); ctx.moveTo(P.l, y); ctx.lineTo(P.l + W, y); ctx.stroke(); ctx.fillText(nits(v), P.l + W + 6, y + 4); });
  if (wf.scale === "display") {
    [50, 25, 10, 1].forEach((pc) => { const y = Y(top * pc / 100); ctx.fillText(pc + "%", 6, y + 4); });
    ctx.strokeStyle = css("--warn"); ctx.beginPath(); ctx.moveTo(P.l, P.t + 0.5); ctx.lineTo(P.l + W, P.t + 0.5); ctx.stroke();
    ctx.fillStyle = css("--warn");
    ctx.fillText("100% · clip", P.l, P.t - 5);
    const t = nits(top) + " nits"; ctx.fillText(t, P.l + W - ctx.measureText(t).width, P.t - 5);
  } else {
    ctx.fillText("source", P.l, P.t - 5);
    const t = "10k nits"; ctx.fillText(t, P.l + W - ctx.measureText(t).width, P.t - 5);
    if (target) {
      ctx.strokeStyle = css("--warn"); ctx.setLineDash([4, 4]);
      const y = Y(target); ctx.beginPath(); ctx.moveTo(P.l, y); ctx.lineTo(P.l + W, y); ctx.stroke(); ctx.setLineDash([]);
    }
  }
  if (parade) {
    ctx.strokeStyle = "rgba(255,255,255,0.25)";
    [1, 2].forEach((k) => { const x = P.l + W * k / 3; ctx.beginPath(); ctx.moveTo(x, P.t); ctx.lineTo(x, P.t + H); ctx.stroke(); });
  }
  // Markers: pixels at the top (clipped) and at black, per column.
  const per = Math.max(1, wf.pixels_per_column || 1);
  const mark = (arr, y, color) => {
    ctx.fillStyle = color;
    const n = parade ? 3 : 1;
    for (let k = 0; k < n; k++)
      arr.forEach((v, c) => {
        if (!v) return;
        const x = P.l + (k * C + c) * W / (C * n), a = Math.min(1, 0.25 + Math.sqrt(v / per));
        ctx.globalAlpha = a; ctx.fillRect(x, y, Math.max(1, W / (C * n)), 3);
      });
    ctx.globalAlpha = 1;
  };
  mark(wf.clipped, P.t - 1, "#e14bc8");
  mark(wf.black, P.t + H - 2, "#5b8def");

  const L1 = { max: [["#5fd0c0", "brightest of red, green, blue"]], luma: [["#5fd0c0", "luminance"]],
    rgb: [["#eb483c", "red"], ["#5feb5f", "green"], ["#466ef5", "blue"]], parade: [["#eb483c", "red"], ["#5feb5f", "green"], ["#466ef5", "blue"]] }[wf.mode];
  const items = L1.map(([c, t]) => `<span><i style="background:${col ? "linear-gradient(90deg,#e5484d,#5feb5f,#466ef5)" : c}"></i>${col ? t + ", in the picture's colours" : t}</span>`);
  if (wf.mode === "rgb") items.push(`<span>overlaps add up: yellow, cyan, white</span>`);
  items.push(`<span><i style="background:#e14bc8"></i>${wf.scale === "display" ? "clipped on the display" : "at 10,000 nits"}</span>`, `<span><i style="background:#5b8def"></i>black (zero)</span>`);
  $("wf-legend").innerHTML = items.join("");
}

// ---- start ----------------------------------------------------------------------

async function start() {
  renderTabs();
  setupWaveformControls();
  $("save-btn").onclick = () => api("save", { method: "POST" }).then(() => { toast("Settings saved"); showUnsaved(false); }).catch((e) => toast(e.message));
  $("revert-btn").onclick = async () => {
    try { settings = await api("revert", { method: "POST" }); showUnsaved(false); toast("Back to the saved settings"); renderPanel(); }
    catch (e) { toast(e.message); }
  };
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
