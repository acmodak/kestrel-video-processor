// SPDX-License-Identifier: GPL-3.0-or-later
// Kestrel web demo: a simulated engine inside the browser.
//
// The real web UI (ui/kestrel_ui/web) talks to /api/*. Here those calls are
// answered by this file instead of kestrel-ui + kestreld: frames recorded from
// the real engine (demo/record.sh) are replayed, settings live in memory, and
// the waveform is computed from the recorded source pictures with the same
// method as src/analysis/waveform.cpp. Nothing is sent anywhere.
"use strict";

(() => {
  const realFetch = window.fetch.bind(window);
  const clone = (o) => JSON.parse(JSON.stringify(o));
  const KEYS = ["menu", "info", "up", "down", "left", "right", "ok", "back"];

  // ---- recorded material -------------------------------------------------------

  const data = { schema: null, defaults: null, reels: {} };
  const ready = (async () => {
    // build.mjs names each file after its contents (data/clip.1a2b3c4d.json)
    // so browsers may keep it for good; without a build, the plain names.
    const files = window.KESTREL_DEMO_FILES || {};
    const get = (p) => realFetch(files[p] || p).then((r) => r.json());
    const [schema, defaults, clip, tp] = await Promise.all([
      get("data/schema.json"), get("data/settings.json"), get("data/clip.json"), get("data/testpattern.json")]);
    Object.assign(data, { schema, defaults, reels: { clip, testpattern: tp } });
    boot();
    // Decode every recorded source picture now, so the scopes never wait.
    [clip, tp].forEach((r) => r.frames.forEach(pqImage));
  })();

  // ---- PQ ------------------------------------------------------------------------

  const M1 = 2610 / 16384, M2 = 2523 / 4096 * 128, C1 = 3424 / 4096, C2 = 2413 / 4096 * 32, C3 = 2392 / 4096 * 32;
  const pqFromNits = (n) => { const y = Math.pow(Math.max(n, 0) / 10000, M1); return Math.pow((C1 + C2 * y) / (1 + C3 * y), M2); };
  const nitsFromPq = (v) => { const p = Math.pow(Math.min(Math.max(v, 0), 1), 1 / M2); return 10000 * Math.pow(Math.max(p - C1, 0) / (C2 - C3 * p), 1 / M1); };
  const NITS = new Float32Array(256).map((_, i) => nitsFromPq(i / 255));

  // ---- state -----------------------------------------------------------------------

  let settings, saved, base = null, profiles = {}, backups = [], room, pausedAt = null, t0 = performance.now();
  let remoteDebug = "read";
  let counters = { ingested: 0, presented: 0, synthesized: 0, flow_late: 0, flow_failed: 0, cuts_ignored: 0, dropped: 0, scene_cuts: 0, render_errors: 0 };
  const bypass = { tonemap: false, interp: false, warp: false, lut: false, ai_limit: false };

  function boot() {
    settings = clone(data.defaults);
    Object.assign(settings.input, { source: "file", path: "/films/Lake at sunset.mkv", loop: true });
    settings.display.peak_nits = 150;
    settings.tonemap.contrast_recovery = 0;
    saved = clone(settings);
    profiles = {
      Film: profileOf(settings),
      "Daytime TV": profileOf(merge(clone(settings), { tonemap: { brightness: 0.6 }, display: { peak_nits: 250 } })),
    };
    room = {
      automation: { enabled: true, port: 44077 },
      aspect_hold: 2,
      triggers: [
        { name: "Masking to scope", enabled: true, on: "aspect", is: "wide", delay: 0,
          action: { type: "tcp", host: "192.168.1.60", port: 23, data: "SCOPE\\r" } },
        { name: "Masking to 16:9", enabled: true, on: "aspect", is: "narrow", delay: 0,
          action: { type: "tcp", host: "192.168.1.60", port: 23, data: "FLAT\\r" } },
      ],
    };
    const now = new Date();
    backups = [1, 2].map((d) => {
      const t = new Date(now - d * 86400e3);
      return { name: "kestrel-" + t.toISOString().slice(0, 19).replace(/[-:]/g, "").replace("T", "-"),
               created: t.toISOString().slice(0, 19), size: 14000,
               bundle: { format: 1, settings: clone(saved), base: null, profiles: clone(profiles), room: clone(room) } };
    });
  }

  function profileOf(s) {
    const p = clone(s);
    ["input", "output", "server", "log_level"].forEach((k) => delete p[k]);
    ["audio", "subtitles"].forEach((k) => p[k] && delete p[k].track);
    if (p.geometry) { delete p.geometry.pattern; delete p.geometry.pattern_focus; }
    if (p.aspect) { delete p.aspect.lock; delete p.aspect.lock_ratio; }
    return p;
  }
  function persistable(s) {
    const p = clone(s);
    p.geometry.pattern = "off"; p.geometry.pattern_focus = -1; p.calibration.generator = "off";
    p.audio.track = -1; p.subtitles.track = -1;
    if (!p.aspect.lock_keep || p.aspect.lock === "auto") { p.aspect.lock = "auto"; p.aspect.lock_ratio = 2.39; }
    return p;
  }
  const unsaved = () => JSON.stringify(persistable(settings)) !== JSON.stringify(persistable(saved));

  // Merge a patch and keep values inside the schema's ranges, like the engine.
  function merge(target, patch) {
    for (const [k, v] of Object.entries(patch)) {
      if (v && typeof v === "object" && !Array.isArray(v) && target[k] && typeof target[k] === "object" && !Array.isArray(target[k]))
        merge(target[k], v);
      else target[k] = clone(v);
    }
    return target;
  }
  // Virtual inputs, simplified: `settings` is what is in use; `shared` holds the
  // values an input has replaced, put back when another input is chosen.
  let shared = {}, savedShared = {};
  const at = (o, p) => p.split(".").reduce((a, k) => (a == null ? undefined : a[k]), o);
  const nest = (p, v) => p.split(".").reduceRight((a, k) => ({ [k]: a }), v);
  const inputPaths = () => (data.schema["input.virtual_inputs"] || {}).paths || [];
  function prune(o) {
    for (const [k, v] of Object.entries(o)) {
      if (v === null) delete o[k];
      else if (v && typeof v === "object" && !Array.isArray(v)) prune(v);
    }
  }
  function edit(patch) {
    const { virtual_inputs, selected, ...input } = patch.input || {}, i = settings.input;
    const rest = { ...patch, input };
    if (virtual_inputs !== undefined || selected !== undefined) {
      for (const [p, v] of Object.entries(shared)) merge(settings, nest(p, v));
      shared = {};
      merge(i.virtual_inputs, virtual_inputs || {});
      prune(i.virtual_inputs);
      if (selected !== undefined) i.selected = selected;
      const cur = i.virtual_inputs[i.selected];
      if (!cur) i.selected = "";
      else {
        const own = inputPaths().filter((p) => at(cur.settings, p) !== undefined);
        for (const p of own) { shared[p] = at(settings, p); merge(settings, nest(p, at(cur.settings, p))); }
        if (selected !== undefined && cur.port === "kodi" && i.source !== "file") i.source = "kodi";
        if (selected !== undefined && cur.port.startsWith("decklink:")) Object.assign(i, { source: "decklink", decklink_device: +cur.port.slice(9) });
        if (selected !== undefined && cur.port.startsWith("v4l2:")) Object.assign(i, { source: "v4l2", v4l2_device: cur.port.slice(5) });
      }
    }
    const before = clone(settings);
    sanitize(merge(settings, rest));
    const cur = i.virtual_inputs[i.selected];
    if (!cur) return;
    for (const p of inputPaths()) {
      const now = at(settings, p);
      if (now === at(before, p)) continue;
      if (!(p in shared)) shared[p] = at(before, p);
      const own = now === shared[p] ? null : now;
      if (own === null) delete shared[p];
      merge(cur.settings, nest(p, own));
    }
    prune(cur.settings);
  }
  function resample(grid, cols, rows, comps) {
    // nested rows of points -> cols x rows, bilinear (keeps the shape when the density changes)
    const out = [];
    const R = grid ? grid.length : 0, C = R && grid[0] ? grid[0].length : 0;
    for (let j = 0; j < rows; j++) {
      const row = [];
      for (let i = 0; i < cols; i++) {
        if (C < 2 || R < 2) { row.push(new Array(comps).fill(0)); continue; }
        const x = i / (cols - 1) * (C - 1), y = j / (rows - 1) * (R - 1);
        const x0 = Math.min(Math.floor(x), C - 2), y0 = Math.min(Math.floor(y), R - 2), fx = x - x0, fy = y - y0;
        row.push(Array.from({ length: comps }, (_, c) => {
          const a = grid[y0][x0][c], b = grid[y0][x0 + 1][c], d = grid[y0 + 1][x0][c], e = grid[y0 + 1][x0 + 1][c];
          return (a * (1 - fx) + b * fx) * (1 - fy) + (d * (1 - fx) + e * fx) * fy;
        }));
      }
      out.push(row);
    }
    return out;
  }
  function sanitize(s) {
    for (const [path, sc] of Object.entries(data.schema)) {
      const keys = path.split("."), last = keys.pop();
      const o = keys.reduce((a, k) => (a ? a[k] : a), s);
      if (!o || !(last in o)) continue;
      if (sc.type === "float" || sc.type === "int") {
        let v = Number(o[last]);
        if (!Number.isFinite(v)) v = sc.min;
        v = Math.min(Math.max(v, sc.min), sc.max);
        o[last] = sc.type === "int" ? Math.round(v) : v;
      } else if (sc.type === "choice" && !sc.options.includes(o[last])) o[last] = sc.options[0];
    }
    const g = s.geometry;
    const fix = (cKey, rKey, key, lo, hi, comps) => {
      const off = g[cKey] <= 0 || g[rKey] <= 0;
      g[cKey] = off ? 0 : Math.min(Math.max(g[cKey], lo), hi);
      g[rKey] = off ? 0 : Math.min(Math.max(g[rKey], lo), hi);
      const ok = Array.isArray(g[key]) && g[key].length === g[rKey] && g[key].every((r) => r.length === g[cKey]);
      if (!ok) g[key] = off ? [] : resample(g[key], g[cKey], g[rKey], comps);
    };
    fix("grid_cols", "grid_rows", "grid", 3, 17, 2);
    fix("conv_cols", "conv_rows", "conv", 3, 9, 4);
    return s;
  }

  // ---- playback ---------------------------------------------------------------------

  function reelName() {
    const src = settings.input.source;
    return src === "file" || src === "decklink" || src === "v4l2" ? "clip" : "testpattern";
  }
  function frameIndex() {
    const reel = data.reels[reelName()];
    const t = (pausedAt ?? performance.now()) - t0;
    return Math.floor(t / 1000 / reel.every) % reel.frames.length;
  }
  const currentFrame = () => data.reels[reelName()].frames[frameIndex()];
  const reelSeconds = () => data.reels[reelName()].frames.length * data.reels[reelName()].every;
  function setPaused(on) {
    const now = performance.now();
    if (on && pausedAt == null) pausedAt = now;
    if (!on && pausedAt != null) { t0 += now - pausedAt; pausedAt = null; }
  }
  // The recorded clip loops, so a seek lands anywhere inside it.
  function seekTo(s) {
    const d = reelSeconds();
    const to = Math.min(Math.max(0, s), d - 0.01);
    t0 = (pausedAt ?? performance.now()) - to * 1000;
    return to;
  }

  // Recorded source picture (PQ), decoded once per frame.
  const pqCache = new Map();
  function pqImage(frame) {
    if (pqCache.has(frame)) return pqCache.get(frame);
    const img = new Image();
    const entry = { ready: false, w: frame.analysis.width, h: frame.analysis.height, px: null };
    img.onload = () => {
      const c = document.createElement("canvas");
      c.width = entry.w; c.height = entry.h;
      const ctx = c.getContext("2d");
      ctx.drawImage(img, 0, 0);
      entry.px = ctx.getImageData(0, 0, entry.w, entry.h).data;
      entry.ready = true;
    };
    img.src = frame.analysis.png;
    pqCache.set(frame, entry);
    return entry;
  }

  // ---- waveform (as src/analysis/waveform.cpp) ---------------------------------------

  function curveFn(curve) {
    const xs = curve.in_nits.map((v) => Math.log(Math.max(v, 1e-4))), ys = curve.out_nits;
    return (n) => {
      if (n <= curve.in_nits[0]) return n * ys[0] / Math.max(curve.in_nits[0], 1e-6);
      const l = Math.log(n);
      if (l >= xs[xs.length - 1]) return ys[ys.length - 1];
      let i = 0;
      while (xs[i + 1] < l) i++;
      const f = (l - xs[i]) / (xs[i + 1] - xs[i]);
      return ys[i] + (ys[i + 1] - ys[i]) * f;
    };
  }
  const b64 = (u8) => { let s = ""; for (let i = 0; i < u8.length; i += 0x8000) s += String.fromCharCode.apply(null, u8.subarray(i, i + 0x8000)); return btoa(s); };

  function waveform(frame, mode, scale, colour) {
    const img = pqImage(frame);
    const C = Math.min(192, img.w || 192), L = 128, display = scale === "display";
    mode = ["max", "luma", "rgb", "parade"].includes(mode) ? mode : "max";
    const ntr = mode === "rgb" || mode === "parade" ? 3 : 1;
    const top = display ? frame.curve.display_peak_nits : 10000, topPq = pqFromNits(top);
    const counts = Array.from({ length: ntr }, () => new Uint32Array(C * L));
    const csum = colour && ntr === 1 ? new Float32Array(C * L * 3) : null;
    const clipped = new Array(C).fill(0), black = new Array(C).fill(0);
    if (!img.ready) return null;
    const tone = curveFn(frame.curve);
    const lvl = (n) => Math.min(Math.max(Math.floor(pqFromNits(Math.min(n, top)) / topPq * L), 0), L - 1);
    for (let y = 0; y < img.h; y++)
      for (let x = 0; x < img.w; x++) {
        const o = (y * img.w + x) * 4, col = Math.floor(x * C / img.w);
        let r = NITS[img.px[o]], g = NITS[img.px[o + 1]], b = NITS[img.px[o + 2]];
        const mpq = Math.max(img.px[o], img.px[o + 1], img.px[o + 2]) / 255;
        if (mpq < 1e-3) black[col]++;
        if (display) {
          const m = Math.max(r, g, b), k = m > 0 ? tone(m) / m : 0;
          r *= k; g *= k; b *= k;
        }
        const mx = Math.max(r, g, b);
        if (mx >= top * 0.995) clipped[col]++;
        if (ntr === 3) {
          counts[0][lvl(r) * C + col]++; counts[1][lvl(g) * C + col]++; counts[2][lvl(b) * C + col]++;
        } else {
          const v = mode === "luma" ? 0.2627 * r + 0.678 * g + 0.0593 * b : mx, cell = lvl(v) * C + col;
          counts[0][cell]++;
          if (csum) { csum[cell * 3] += r; csum[cell * 3 + 1] += g; csum[cell * 3 + 2] += b; }
        }
      }
    const traces = counts.map((cnt) => {
      let mx = 1;
      for (const v of cnt) if (v > mx) mx = v;
      const d = new Uint8Array(C * L);
      for (let i = 0; i < d.length; i++) d[i] = cnt[i] ? Math.max(1, Math.round(255 * Math.sqrt(cnt[i] / mx))) : 0;
      return b64(d);
    });
    const out = { columns: C, levels: L, mode, scale: display ? "display" : "source", top_nits: top, traces,
                  clipped, black, pixels_per_column: img.w * img.h / C };
    if (csum) {
      const c8 = new Uint8Array(C * L * 3);
      for (let i = 0; i < C * L; i++) {
        if (!counts[0][i]) continue;
        const s = [csum[i * 3], csum[i * 3 + 1], csum[i * 3 + 2]];
        const v = [1.6605 * s[0] - 0.5876 * s[1] - 0.0728 * s[2], -0.1246 * s[0] + 1.1329 * s[1] - 0.0083 * s[2],
                   -0.0182 * s[0] - 0.1006 * s[1] + 1.1187 * s[2]].map((q) => Math.max(q, 0));
        const m = Math.max(...v);
        for (let c = 0; c < 3; c++) c8[i * 3 + c] = m > 0 ? Math.round(255 * Math.pow(v[c] / m, 1 / 2.2)) : 255;
      }
      out.colour = b64(c8);
    }
    return out;
  }

  // ---- live state -----------------------------------------------------------------------

  function histogram(frame) {
    const img = pqImage(frame), h = new Array(128).fill(0);
    if (!img.ready) return h;
    for (let i = 0; i < img.px.length; i += 4)
      h[Math.min(127, Math.floor(Math.max(img.px[i], img.px[i + 1], img.px[i + 2]) / 255 * 128))]++;
    return h;
  }
  function roomState(st) {
    const r = st.aspect.ratio;
    return {
      hdr: st.source.hdr ? "hdr" : "sdr",
      aspect: r < 1.9 ? "narrow" : r < 2.2 ? "medium" : "wide",
      playback: settings.input.source === "idle" ? "idle" : pausedAt != null ? "paused" : "playing",
      input: settings.input.source,
      game: "off",
    };
  }
  function status() {
    const fr = currentFrame(), st = clone(fr.status);
    if (pausedAt == null) { counters.ingested += 6; counters.presented += 6; }
    st.counters = counters;
    st.output.width = settings.display.width; st.output.height = settings.display.height;
    const lock = settings.aspect;
    st.aspect.detected = st.aspect.ratio;
    st.aspect.lock = lock.lock;
    if (lock.lock === "ratio") st.aspect.ratio = lock.lock_ratio;
    st.aspect_lock = { lock: lock.lock, ratio: lock.lock_ratio };
    st.unsaved = unsaved();
    const vi = settings.input.virtual_inputs[settings.input.selected];
    st.virtual_input = { id: vi ? settings.input.selected : "", name: vi ? vi.name : "" };
    st.bypass = bypass;
    st.frozen = pausedAt != null;
    st.histogram = histogram(fr);
    st.timings_ms = { ingest: 1.9, analysis: 0.8, flow: 0, synth: 0, wait: 14.2, render: 2.6, present: 0.4, frame: 19.9 };
    st.ai_upscaling = settings.scaling.ai_upscaler === "off"
      ? { setting: "off", model: "", state: "off", reason: "", gpu_ms: 0, limit_ms: 16.7 }
      : { setting: settings.scaling.ai_upscaler, model: "", state: "idle", reason: "not in the demo", gpu_ms: 0, limit_ms: 16.7 };
    st.menu_open = false;
    st.projector = { memory: 0, picture_mode: "", error: "" };
    st.calibration = { generator: "off", connected: false, patches: 0, error: "" };
    st.tracks = {};
    st.playback = { state: roomState(st).playback, position: frameIndex() * data.reels[reelName()].every,
                    duration: reelSeconds(), can_seek: reelName() === "clip" && settings.input.source === "file",
                    path: settings.input.source === "file" ? settings.input.path : "" };
    st.source.description = data.reels[reelName()].title + " (recorded)";
    // A screen and a receiver, each on its own cable.
    const lit = !!settings.audio.light_ports;
    st.output.display = "Projector (HDMI-0)";
    st.sound_ports = { screens: ["Projector (HDMI-0)", "AV receiver (HDMI-1)"], lit: lit ? ["AV receiver (HDMI-1)"] : [], ports: [
      { device: "hdmi:CARD=NVidia,DEV=0", screen: "Projector" },
      { device: "hdmi:CARD=NVidia,DEV=1", screen: lit ? "AV receiver" : "" }] };
    return st;
  }

  // ---- the API -----------------------------------------------------------------------------

  const DEMO = "Not in the demo: this needs the real box";
  // ---- log lines (the Logs page) ------------------------------------------------------------
  const logLines = { engine: [], ui: [] };
  const logSeq = { engine: 0, ui: 0 };
  const addLog = (src, level, module, message) => {
    logLines[src].push({ seq: ++logSeq[src], time: Date.now() / 1000, level, module, message });
    if (logLines[src].length > 500) logLines[src].shift();
  };
  addLog("engine", "info", "engine", "kestreld (demo) started");
  addLog("engine", "info", "gpu", "Vulkan device: simulated");
  addLog("engine", "info", "flow", "no RIFE model set (interp.model_path / interp.ncnn_model_path): using the CPU estimator");
  addLog("engine", "info", "flow", "motion estimator: cpu-lk");
  addLog("engine", "info", "engine", "clock: audio");
  addLog("ui", "info", "server", "web UI on http://0.0.0.0:8080/ (engine: /run/kestrel/kestreld.sock)");
  addLog("ui", "info", "automation", "listening on port 44077");
  const logFiles = { folder: "", keep_days: 0, compress: true };
  let logTick = 0;
  setInterval(() => {
    logTick++;
    addLog("engine", "debug", "flow", `pair ${logTick * 24}: ${(40 + (logTick * 7) % 25).toFixed(1)}% inconsistent, speed ${(2 + (logTick % 5)).toFixed(2)} flow px`);
    if (logTick % 7 === 0) addLog("engine", "info", "tonemap", "scene cut: new shot");
    if (logTick % 23 === 0) addLog("ui", "warn", "room", "trigger 1 (masking) on aspect wide -> tcp 192.168.1.40:23 failed: demo: no network here");
  }, 3000);
  const logDownload = () => ["Kestrel logs (demo)", "", ...[...logLines.engine.map((l) => ["engine", l]), ...logLines.ui.map((l) => ["ui", l])]
    .sort((a, b) => a[1].time - b[1].time)
    .map(([s, l]) => `${new Date(l.time * 1000).toISOString()} ${s.padEnd(6)} ${l.level.padEnd(5)} ${l.module.padEnd(9)} ${l.message}`)].join("\n") + "\n";

  function api(method, path, query, body) {
    const parts = path.split("/").slice(2).map(decodeURIComponent); // "", "api", ...
    const head = parts[0];
    if (head === "status") return status();
    if (head === "inputs") {
      // A made-up box: one card with two inputs and an HDMI capture stick.
      const names = (settings.input && settings.input.port_names) || {};
      const ports = [
        { id: "decklink:0", kind: "decklink", device: 0, hw_name: "DeckLink 8K Pro (1)", signal: "locked", format: "3840x2160 23.976" },
        { id: "decklink:1", kind: "decklink", device: 1, hw_name: "DeckLink 8K Pro (2)", signal: "none", format: "" },
        { id: "v4l2:/dev/video0", kind: "v4l2", device: "/dev/video0", hw_name: "USB3 HDMI capture", signal: "unknown", format: "" },
      ].map((p) => ({ ...p, name: names[p.id] || "",
        active: settings.input && ((settings.input.source === "decklink" && p.id === "decklink:" + settings.input.decklink_device) ||
          (settings.input.source === "v4l2" && p.id === "v4l2:" + settings.input.v4l2_device)) }));
      return { kinds: ["decklink", "v4l2"], ports };
    }
    if (head === "logs" && parts[1] === "files") {
      const info = () => ({ config: logFiles, today_bytes: 184320, waiting: [], dir: "/var/lib/kestrel/logs",
        last_move: logFiles.folder ? { at: "2026-12-07 00:00", file: "kestrel-2026-12-06.log.gz", error: "" } : { at: "", file: "", error: "" } });
      if (method === "GET") return info();
      if (parts[2] === "test") return { error: "demo: no folders here" };
      if (parts[2] === "move") return { ...info(), done: [] };
      if (body && body.folder && !body.folder.startsWith("/")) throw new Error("the folder must be a full path");
      Object.assign(logFiles, body || {});
      return info();
    }
    if (head === "logs") {
      const ea = Number(query.get("engine_after") || 0), ua = Number(query.get("ui_after") || 0);
      return { engine: logLines.engine.filter((l) => l.seq > ea), ui: logLines.ui.filter((l) => l.seq > ua),
        engine_last: logSeq.engine, ui_last: logSeq.ui, level: settings.log_level || "info" };
    }
    if (head === "auth") {
      if (parts[1] === "password") throw new Error("Not in the demo: on a real box this sets the password");
      return { required: false, signed_in: true };
    }
    if (head === "schema") return data.schema;
    if (head === "settings") {
      if (method === "POST") {
        const r = status().aspect.ratio;
        edit(body || {});
        if (settings.aspect.lock === "hold") Object.assign(settings.aspect, { lock: "ratio", lock_ratio: Math.round(r * 1000) / 1000 });
      }
      return settings;
    }
    if (head === "scopes") {
      const fr = currentFrame();
      const out = { curve: fr.curve, preview: { width: 960, height: 540, src: fr.preview } };
      const wf = waveform(fr, query.get("waveform"), query.get("scale"), query.get("colour") === "1");
      if (wf) out.waveform = wf;
      return out;
    }
    if (head === "save") {
      if (body && body.scope === "all" && settings.input.selected) {
        const id = settings.input.selected, was = ((saved.input.virtual_inputs || {})[id] || {}).settings;
        const own = settings.input.virtual_inputs[id].settings;
        for (const p of inputPaths())
          if (at(own, p) !== undefined && at(own, p) !== at(was, p)) { merge(own, nest(p, null)); delete shared[p]; }
        prune(own);
      }
      saved = clone(settings); savedShared = clone(shared);
      return { saved: true };
    }
    if (head === "revert") {
      shared = clone(savedShared);
      const live = { geometry: { pattern: settings.geometry.pattern, pattern_focus: settings.geometry.pattern_focus } };
      settings = merge(clone(saved), live);
      return settings;
    }
    if (head === "layers") {
      const strip = (s) => { const p = persistable(s); delete p.input; return p; };
      const diffs = [];
      const walk = (a, b, pre) => Object.keys(Object.assign({}, a, b)).sort().forEach((k) => {
        if (a && b && a[k] && b[k] && typeof a[k] === "object" && !Array.isArray(a[k])) walk(a[k], b[k], pre + k + ".");
        else if (JSON.stringify(a && a[k]) !== JSON.stringify(b && b[k])) diffs.push(pre + k);
      });
      if (base) walk(strip(settings), strip(base), "");
      return { unsaved: unsaved(), base: !!base, base_differs: base ? diffs : [] };
    }
    if (head === "base") {
      if (parts[1] === "restore") { const b = clone(base); delete b.input; sanitize(merge(settings, b)); return settings; }
      base = method === "DELETE" ? null : persistable(settings);
      return api("GET", "/api/layers", query);
    }
    if (head === "profiles") {
      if (parts.length === 1) return { profiles: Object.keys(profiles).sort() };
      const n = parts[1];
      if (parts[2] === "load") { sanitize(merge(settings, clone(profiles[n]))); return settings; }
      if (method === "DELETE") { delete profiles[n]; return { deleted: n }; }
      profiles[n] = profileOf(settings);
      return { saved: n };
    }
    if (head === "backups") {
      if (parts.length === 1 && method === "GET") return { backups: backups.map(({ bundle, ...b }) => b) };
      if (parts.length === 1 || parts[1] === "import") {
        const t = new Date();
        const b = { name: "kestrel-" + t.toISOString().slice(0, 19).replace(/[-:]/g, "").replace("T", "-"),
                    created: t.toISOString().slice(0, 19), size: 15000,
                    bundle: parts[1] === "import" ? body : { format: 1, settings: persistable(saved), base, profiles: clone(profiles), room: clone(room) } };
        if (!b.bundle || typeof b.bundle.settings !== "object") throw new Error("not a Kestrel backup (no settings)");
        backups.unshift(b);
        return { backup: b.name };
      }
      const b = backups.find((x) => x.name === parts[1]);
      if (!b) throw new Error("unknown backup");
      if (parts[2] === "restore") {
        base = b.bundle.base; profiles = clone(b.bundle.profiles || {}); if (b.bundle.room) room = clone(b.bundle.room);
        const s = clone(b.bundle.settings); delete s.input;
        sanitize(merge(settings, s));
        return settings;
      }
      if (method === "DELETE") { backups = backups.filter((x) => x !== b); return { deleted: b.name }; }
      return b.bundle;
    }
    if (head === "room") {
      if (parts[1] === "test") return { error: "the demo sends nothing; on a real box this goes to the device" };
      if (method === "POST") { room = clone(body); return { config: room, automation: { running: true, port: room.automation.port, clients: 0, error: "" } }; }
      return { config: room, state: roomState(status()), results: {},
               events: { hdr: ["hdr", "sdr"], aspect: ["narrow", "medium", "wide"], playback: ["playing", "paused", "ended", "idle"],
                         input: ["file", "decklink", "v4l2", "patterns", "testpattern", "idle"], game: ["on", "off"] },
               automation: room.automation.enabled ? { running: true, port: room.automation.port, clients: 0, error: "" } : { running: false } };
    }
    if (head === "seek") {
      const pos = frameIndex() * data.reels[reelName()].every;
      const to = body && typeof body.to === "number" ? body.to : body && typeof body.by === "number" ? pos + body.by : null;
      if (to == null) throw new Error('send {"to": seconds} or {"by": seconds}');
      return { to: seekTo(to) };
    }
    if (head === "compare" && parts[1] === "hold") {
      settings.compare = { ...settings.compare, mode: "held" };
      return { compare: settings.compare };
    }
    if (head === "compare" && parts[1] === "capture")
      throw new Error("the demo has no video engine to take a picture from; a real box saves a PNG");
    if (head === "pause") {
      setPaused(body && typeof body.on === "boolean" ? body.on : pausedAt == null);
      return { paused: pausedAt != null };
    }
    if (head === "load") {
      // A GTX 1070 box playing 4K with motion, wobbling a little.
      const w = (a, b) => a + Math.random() * (b - a);
      return { time: Date.now() / 1000, cpus: 8, cpu: w(28, 36), memory: { used_mb: w(3900, 4000), total_mb: 15900 },
               engine: { cpu: w(140, 170), rss_mb: w(2100, 2200),
                         threads: [{ name: "kestrel-present", cpu: w(80, 95) }, { name: "kestrel flow", cpu: w(20, 30) },
                                   { name: "av:hevc:df1", cpu: w(10, 14) }] },
               gpu: { name: "NVIDIA GeForce GTX 1070", busy: w(70, 85), decoder: w(30, 40), mem_used_mb: w(5000, 5200),
                      mem_total_mb: 8192, temp_c: w(63, 66), clock_mhz: w(1580, 1620), clock_max_mhz: 1911, power_w: w(110, 130),
                      fan_percent: w(44, 47) },
               cpu_info: { name: "Intel Core i7-7700", temp_c: w(54, 58), limit_c: 100, power_w: w(36, 44) },
               fans: [{ name: "CPU fan", rpm: Math.round(w(1080, 1110)) }, { name: "Rear fan", rpm: Math.round(w(790, 810)) }] };
    }
    if (head === "remote-debug") {
      if (method === "POST") {
        if (!body || !["off", "read", "control"].includes(body.access)) throw new Error("access must be off, read or control");
        if (body.access === "control") throw new Error("set a web UI password first: anyone on the network could turn this on");
        remoteDebug = body.access;
      }
      return { access: remoteDebug, source: remoteDebug === "read" ? "default" : "web", until: 0, until_restart: false,
               locked: false, password_set: false, commands: [] };
    }
    if (head === "shares") {
      if (method !== "GET") throw new Error("demo: no network here");
      const share = (id, name, path, category, extra) => ({ id, name, kind: "nfs", host: "192.168.1.20", path, category,
        folder_names: false, write: false, has_password: false, at: "/mnt/kestrel/" + id, mounted: true, error: "", detail: "",
        in_kodi: true, ...extra });
      return { shares: [share("films", "Films", "/mnt/pool/films", "movies"),
                        share("tv_shows", "TV shows", "media/TV shows", "tvshows", { kind: "smb", user: "kodi", has_password: true }),
                        share("concerts", "Concerts", "/mnt/pool/concerts", "videos", { mounted: false, in_kodi: false,
                          error: "the NAS refuses this box: allow its address in the NFS export's settings" })],
               others: [{ at: "/mnt/nas/music", kind: "nfs", source: "192.168.1.20:/mnt/pool/music" }], allowed: true, busy: false,
               missing: [], kodi: { waiting: true, error: "", running: true, on: true } };
    }
    if (head === "system") {
      if (method !== "GET") throw new Error("demo: nothing to restart here");
      const t0 = Math.floor(Date.now() / 1000) - 5400;
      const svc = (unit, label, extra) => ({ unit, label, installed: true, active: "active", sub: "running", enabled: true,
                                             since: t0, restarts: 0, pid: 1000, ...extra });
      return { services: [svc("kestreld", "Engine (kestreld)"), svc("kestrel-ui", "Web UI (kestrel-ui)"),
                          svc("kestrel-kodi", "Kodi (kestrel-kodi)", { active: "inactive", sub: "dead", enabled: false, since: 0, pid: 0 })],
               uptime_s: 5460, hostname: "kestrel-demo", allowed: true, pending: "", error: "" };
    }
    if (head === "key") { if (!KEYS.includes(parts[1])) throw new Error("unknown key"); return { sent: parts[1] }; }
    if (head === "projector") return { memory: 0, picture_mode: "", error: "demo: no projector here" };
    if (head === "luts") { if (method !== "GET") throw new Error(DEMO); return { dir: "/var/lib/kestrel/luts", luts: [] }; }
    if (head === "debug") {
      if (parts[1] === "bypass") Object.assign(bypass, body || {});
      if (parts[1] === "freeze") setPaused(!!(body && body.on));
      if (parts[1] === "tap" || parts[1] === "trace") throw new Error(DEMO);
      return {};
    }
    throw Object.assign(new Error("not found"), { status: 404 });
  }

  window.fetch = async (input, init = {}) => {
    const url = new URL(typeof input === "string" ? input : input.url, location.href);
    if (!url.pathname.startsWith("/api/")) return realFetch(input, init);
    await ready;
    if (url.pathname === "/api/logs/download")
      return new Response(logDownload(), { status: 200, headers: { "Content-Type": "text/plain",
        "Content-Disposition": 'attachment; filename="kestrel-logs-demo.txt"' } });
    let body = init.body;
    if (typeof body === "string") { try { body = JSON.parse(body); } catch (e) { /* raw upload */ } }
    try {
      const out = api((init.method || "GET").toUpperCase(), url.pathname, url.searchParams, body);
      return new Response(JSON.stringify(out), { status: 200, headers: { "Content-Type": "application/json" } });
    } catch (e) {
      return new Response(JSON.stringify({ error: e.message }), { status: e.status || 400, headers: { "Content-Type": "application/json" } });
    }
  };

  // ---- banner -------------------------------------------------------------------------------

  document.addEventListener("DOMContentLoaded", () => {
    const b = document.createElement("div");
    b.className = "demo-banner";
    b.innerHTML = `<b>Demo.</b> Kestrel's real web UI on a simulated engine that replays recorded frames. Changes stay in this tab; nothing controls real hardware.
      <a href="https://github.com/acmodak/kestrel-video-processor" target="_blank" rel="noopener">Kestrel on GitHub</a>`;
    document.body.prepend(b);
  });
  // Links straight to the API (backup downloads) are answered here too.
  document.addEventListener("click", async (e) => {
    const a = e.target.closest && e.target.closest('a[href^="/api/"]');
    if (!a) return;
    e.preventDefault();
    const r = await window.fetch(a.getAttribute("href"));
    const url = URL.createObjectURL(new Blob([await r.text()], { type: "application/json" }));
    const dl = Object.assign(document.createElement("a"), { href: url, download: a.getAttribute("download") || "kestrel.json" });
    dl.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  });
})();
