// SPDX-License-Identifier: GPL-3.0-or-later
// Geometry editor. Mirrors the engine's model (src/geometry/warp_map.cpp) so the
// mesh drawn here is the shape the picture takes on the screen. Lens distortion
// is not drawn.
import { useCallback, useEffect, useReducer, useRef, useState } from "react";
import { post } from "../api";
import { useStore } from "../store";
import { Advanced, ConfirmButton, Controls, Group, Note, NumberBox, Row, Seg, Switch } from "../ui";
import { clone, cssVar, errMsg, type Obj } from "../util";

type Pt = [number, number];
const K8: Pt[] = [[0, 0], [0.5, 0], [1, 0], [1, 0.5], [1, 1], [0.5, 1], [0, 1], [0, 0.5]];
const K8_NAMES = ["Top left", "Top centre", "Top right", "Right centre", "Bottom right", "Bottom centre", "Bottom left", "Left centre"];
const GRID_SIZES: Pt[] = [[0, 0], [3, 3], [5, 3], [5, 5], [9, 5], [9, 9], [17, 9], [17, 17]];
const CONV_SIZES: Pt[] = [[0, 0], [3, 3], [5, 3], [5, 5], [9, 5], [9, 9]];
const PAD = 0.07; // margin around the raster in the editor
type Mode = "keystone" | "grid" | "convergence";

function shape8(xi: number, eta: number) {
  return K8.map(([px, py]) => {
    const a = px * 2 - 1, b = py * 2 - 1;
    if (a && b) return 0.25 * (1 + xi * a) * (1 + eta * b) * (xi * a + eta * b - 1);
    if (!a) return 0.5 * (1 - xi * xi) * (1 + eta * b);
    return 0.5 * (1 + xi * a) * (1 - eta * eta);
  });
}
const catmull = (p0: number, p1: number, p2: number, p3: number, t: number) => {
  const t2 = t * t, t3 = t2 * t;
  return 0.5 * (2 * p1 + (p2 - p0) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t2 + (3 * p1 - p0 - 3 * p2 + p3) * t3);
};
function gridOff(G: Obj, x: number, y: number): Pt {
  const C = G.grid_cols, R = G.grid_rows, g = G.grid;
  if (C < 2 || R < 2 || !g || g.length !== R) return [0, 0];
  const gx = Math.min(Math.max(x, 0), 1) * (C - 1), gy = Math.min(Math.max(y, 0), 1) * (R - 1);
  const ix = Math.min(Math.floor(gx), C - 2), iy = Math.min(Math.floor(gy), R - 2);
  const fx = gx - ix, fy = gy - iy;
  const raw = (i: number, j: number, c: number): number => g[j][i][c];
  const ex = (i: number, j: number, c: number): number =>
    i < 0 ? 2 * raw(0, j, c) - raw(1, j, c) : i >= C ? 2 * raw(C - 1, j, c) - raw(C - 2, j, c) : raw(i, j, c);
  const at = (i: number, j: number, c: number): number =>
    j < 0 ? 2 * ex(i, 0, c) - ex(i, 1, c) : j >= R ? 2 * ex(i, R - 1, c) - ex(i, R - 2, c) : ex(i, j, c);
  return [0, 1].map((c) => {
    const rows = [0, 1, 2, 3].map((k) => {
      const j = iy - 1 + k;
      return catmull(at(ix - 1, j, c), at(ix, j, c), at(ix + 1, j, c), at(ix + 2, j, c), fx);
    });
    return catmull(rows[0], rows[1], rows[2], rows[3], fy);
  }) as Pt;
}
// Where picture position (x, y) lands on the screen.
function forward(G: Obj, x: number, y: number, mag = 1): Pt {
  if (!G.enabled) return [x, y];
  const N = shape8(x * 2 - 1, y * 2 - 1);
  let dx = 0, dy = 0;
  N.forEach((n, i) => {
    dx += n * G.points[i][0];
    dy += n * G.points[i][1];
  });
  const [gx, gy] = gridOff(G, x, y);
  const u = 2 * x - 1, v = 2 * y - 1;
  dx += gx;
  dy += gy + 0.5 * G.curve_edge_height * v * u * u + G.curve_smile * u * u;
  return [x + dx * mag, y + dy * mag];
}
const toCanvas = (cv: HTMLCanvasElement, p: Pt): Pt => {
  const iw = cv.width * (1 - 2 * PAD), ih = cv.height * (1 - 2 * PAD);
  return [cv.width * PAD + p[0] * iw, cv.height * PAD + p[1] * ih];
};

interface Handle { n: Pt; off: number[]; name: string; focus: number }

export function Geometry() {
  const { settings, status, setSettings, toast } = useStore();
  const G = useRef<Obj>(clone(settings.geometry || {}));
  const [, redraw] = useReducer((x: number) => x + 1, 0);
  const [mode, setMode] = useState<Mode>("keystone");
  const [sel, setSel] = useState(-1);
  const [step, setStep] = useState(1);
  const [mag, setMag] = useState(1);
  const [zone, setZone] = useState(-1);
  const cv = useRef<HTMLCanvasElement>(null), map = useRef<HTMLCanvasElement>(null);
  const drag = useRef<Pt | null>(null);
  const pendingKeys = useRef<Obj>({});
  const sendTimer = useRef<number>(0);
  const g = G.current;

  const outSize = (): Pt => {
    const o = status?.output;
    if (o?.width && o?.height) return [o.width, o.height];
    const d = settings.display || {};
    return [d.width || 3840, d.height || 2160];
  };

  // Batched, short-delay patches while points move.
  const send = useCallback((keys: string[]) => {
    keys.forEach((k) => (pendingKeys.current[k] = G.current[k]));
    clearTimeout(sendTimer.current);
    sendTimer.current = window.setTimeout(async () => {
      const body = { geometry: pendingKeys.current };
      pendingKeys.current = {};
      try {
        setSettings(await post<Obj>("settings", body));
      } catch (e) {
        toast(errMsg(e));
      }
    }, 60);
  }, [setSettings, toast]);

  // Immediate patch, taking the engine's answer (e.g. a resampled grid).
  const patchNow = async (p: Obj) => {
    try {
      const s = await post<Obj>("settings", { geometry: p });
      setSettings(s);
      G.current = clone(s.geometry);
      redraw();
    } catch (e) {
      toast(errMsg(e));
    }
  };

  const handles = (): Handle[] => {
    if (mode === "keystone") return K8.map((n, i) => ({ n, off: g.points[i], name: K8_NAMES[i], focus: i }));
    if (mode === "grid" && g.grid_cols >= 2) {
      const out: Handle[] = [];
      for (let j = 0; j < g.grid_rows; j++)
        for (let i = 0; i < g.grid_cols; i++)
          out.push({ n: [i / (g.grid_cols - 1), j / (g.grid_rows - 1)], off: g.grid[j][i], name: `Row ${j + 1}, column ${i + 1}`, focus: 100 + j * g.grid_cols + i });
      return out;
    }
    return [];
  };

  const select = (k: number | null) => {
    const hs = handles();
    const s = k === null || !hs.length ? -1 : ((k % hs.length) + hs.length) % hs.length;
    setSel(s);
    g.pattern_focus = s >= 0 ? hs[s].focus : -1;
    send(["pattern_focus"]);
  };
  const nudge = (dxPx: number, dyPx: number) => {
    const hs = handles();
    if (sel < 0 || !hs[sel]) return;
    const [W, H] = outSize(), off = hs[sel].off, lim = mode === "grid" ? 0.1 : 0.25;
    off[0] = Math.max(-lim, Math.min(lim, off[0] + dxPx / W));
    off[1] = Math.max(-lim, Math.min(lim, off[1] + dyPx / H));
    send([mode === "grid" ? "grid" : "points"]);
    redraw();
  };
  const zero = () => {
    const hs = handles();
    if (sel < 0 || !hs[sel]) return;
    hs[sel].off[0] = 0;
    hs[sel].off[1] = 0;
    send([mode === "grid" ? "grid" : "points"]);
    redraw();
  };

  // ---- drawing the mesh ----
  useEffect(() => {
    const c = cv.current;
    if (!c || mode === "convergence") return;
    const ctx = c.getContext("2d")!;
    ctx.clearRect(0, 0, c.width, c.height);
    const [x0, y0] = toCanvas(c, [0, 0]), [x1, y1] = toCanvas(c, [1, 1]);
    ctx.fillStyle = cssVar("--scope-bg");
    ctx.fillRect(x0, y0, x1 - x0, y1 - y0);
    ctx.setLineDash([5, 5]);
    ctx.strokeStyle = cssVar("--plot-mid");
    ctx.strokeRect(x0, y0, x1 - x0, y1 - y0);
    ctx.setLineDash([]);
    const line = (pts: Pt[], color: string, w: number) => {
      ctx.strokeStyle = color;
      ctx.lineWidth = w;
      ctx.beginPath();
      pts.forEach((p, i) => {
        const [x, y] = toCanvas(c, forward(g, p[0], p[1], mag));
        if (i) ctx.lineTo(x, y);
        else ctx.moveTo(x, y);
      });
      ctx.stroke();
      ctx.lineWidth = 1;
    };
    const S = 48, strong = cssVar("--plot-strong"), faint = cssVar("--plot-line");
    for (let i = 0; i <= 16; i++) {
      const t = i / 16, edge = i === 0 || i === 16;
      line(Array.from({ length: S + 1 }, (_, k): Pt => [t, k / S]), edge || i === 8 ? strong : faint, edge ? 2 : 1);
    }
    for (let j = 0; j <= 9; j++) {
      const t = j / 9, edge = j === 0 || j === 9;
      line(Array.from({ length: S + 1 }, (_, k): Pt => [k / S, t]), edge ? strong : faint, edge ? 2 : 1);
    }
    line(Array.from({ length: S + 1 }, (_, k): Pt => [k / S, 0.5]), strong, 1);
    handles().forEach((h, i) => {
      const [x, y] = toCanvas(c, forward(g, h.n[0], h.n[1], mag));
      const on = i === sel;
      ctx.fillStyle = on ? cssVar("--plot-measure") : cssVar("--plot-limit");
      ctx.beginPath();
      ctx.arc(x, y, on ? 8 : mode === "grid" ? 4.5 : 6.5, 0, Math.PI * 2);
      ctx.fill();
      if (on) {
        ctx.strokeStyle = cssVar("--plot-measure");
        ctx.beginPath();
        ctx.arc(x, y, 15, 0, Math.PI * 2);
        ctx.stroke();
      }
    });
  });

  const pick = (ev: React.PointerEvent<HTMLCanvasElement>) => {
    const c = cv.current!, r = c.getBoundingClientRect(), sx = c.width / r.width;
    const mx = (ev.clientX - r.left) * sx, my = (ev.clientY - r.top) * (c.height / r.height);
    let best = -1, bd = 18 * sx;
    handles().forEach((h, i) => {
      const [x, y] = toCanvas(c, forward(g, h.n[0], h.n[1], mag));
      const d = Math.hypot(x - mx, y - my);
      if (d < bd) {
        bd = d;
        best = i;
      }
    });
    return { best, mx, my };
  };

  const hs = handles();
  const [W, H] = outSize();
  const readout = sel >= 0 && hs[sel]
    ? `${hs[sel].name} · ${(hs[sel].off[0] * W).toFixed(1)} px across, ${(hs[sel].off[1] * H).toFixed(1)} px down`
    : hs.length ? "Click a point to select it, then drag it or use the arrow keys." : "Choose a grid size to add fine-warp points.";
  const sizeIdx = Math.max(0, GRID_SIZES.findIndex(([c, r]) => c === g.grid_cols && r === g.grid_rows));

  return (
    <>
      <Group title="Correction">
        <Row name="Geometry correction" help="Everything on this page; off shows the picture unwarped">
          <Switch checked={g.enabled} label="Geometry correction" onChange={(c) => { g.enabled = c; send(["enabled"]); redraw(); }} />
        </Row>
        <Row name="Pattern on the screen" help="Drawn through the correction, in place of the picture">
          <Seg label="Pattern" value={g.pattern as string} onChange={(p) => { g.pattern = p; send(["pattern"]); redraw(); }}
            options={[["off", "Off"], ["grid", "Grid"], ["points", "Points"], ["convergence", "Convergence"]]} />
        </Row>
      </Group>

      <Group title="Points">
        <Seg wide label="What to adjust" value={mode} onChange={(m) => { setMode(m); setSel(-1); g.pattern_focus = -1; send(["pattern_focus"]); }}
          options={[["keystone", "Keystone (8 points)"], ["grid", "Fine grid"], ["convergence", "Convergence"]]} />
        {mode === "convergence" ? (
          <Convergence g={g} send={send} patchNow={patchNow} redraw={redraw} zone={zone} setZone={setZone} map={map} />
        ) : (
          <>
            {mode === "grid" && (
              <Row name="Grid points" help="Columns × rows, spread over the whole screen. Changing the size keeps the shape.">
                <select aria-label="Grid size" value={sizeIdx}
                  onChange={async (e) => { const [c, r] = GRID_SIZES[+e.target.value]; setSel(-1); await patchNow({ grid_cols: c, grid_rows: r }); }}>
                  {GRID_SIZES.map(([c, r], i) => <option key={i} value={i}>{c ? `${c} × ${r}` : "Off"}</option>)}
                </select>
              </Row>
            )}
            <canvas ref={cv} className="geo" width={960} height={560} tabIndex={0}
              aria-label="Geometry editor: click a point, drag it or use the arrow keys"
              onPointerDown={(ev) => {
                const { best, mx, my } = pick(ev);
                cv.current!.focus();
                if (best < 0) return;
                if (best !== sel) select(best);
                drag.current = [mx, my];
                cv.current!.setPointerCapture(ev.pointerId);
              }}
              onPointerMove={(ev) => {
                if (!drag.current) return;
                const c = cv.current!, r = c.getBoundingClientRect();
                const mx = (ev.clientX - r.left) * (c.width / r.width), my = (ev.clientY - r.top) * (c.height / r.height);
                const iw = c.width * (1 - 2 * PAD), ih = c.height * (1 - 2 * PAD);
                nudge(((mx - drag.current[0]) / iw / mag) * W, ((my - drag.current[1]) / ih / mag) * H);
                drag.current = [mx, my];
              }}
              onPointerUp={() => (drag.current = null)}
              onPointerCancel={() => (drag.current = null)}
              onKeyDown={(ev) => {
                const s = step * (ev.shiftKey ? 4 : 1);
                const k: Record<string, Pt> = { ArrowLeft: [-s, 0], ArrowRight: [s, 0], ArrowUp: [0, -s], ArrowDown: [0, s] };
                if (k[ev.key]) { nudge(k[ev.key][0], k[ev.key][1]); ev.preventDefault(); }
                else if (ev.key === "]" || (ev.key === "Tab" && !ev.shiftKey)) { select(sel + 1); ev.preventDefault(); }
                else if (ev.key === "[" || (ev.key === "Tab" && ev.shiftKey)) { select(sel < 0 ? -1 : sel - 1); ev.preventDefault(); }
                else if (ev.key === "0") zero();
                else if (ev.key === "Escape") select(null);
              }} />
            <div className="geo-bar">
              <span className="note readout">{readout}</span>
              <label className="note">Step <select value={step} onChange={(e) => setStep(+e.target.value)}>{[0.25, 0.5, 1, 4, 16].map((v) => <option key={v}>{v}</option>)}</select> px</label>
              <label className="note">Magnify <select value={mag} onChange={(e) => setMag(+e.target.value)}>{[1, 2, 4, 8].map((v) => <option key={v}>{v}</option>)}</select>×</label>
            </div>
            <div className="buttons">
              <button type="button" className="btn ghost" title="Previous point ( [ )" onClick={() => select(sel < 0 ? -1 : sel - 1)}>‹</button>
              <button type="button" className="btn ghost" title="Left" onClick={() => nudge(-step, 0)}>←</button>
              <button type="button" className="btn ghost" title="Up" onClick={() => nudge(0, -step)}>↑</button>
              <button type="button" className="btn ghost" title="Down" onClick={() => nudge(0, step)}>↓</button>
              <button type="button" className="btn ghost" title="Right" onClick={() => nudge(step, 0)}>→</button>
              <button type="button" className="btn ghost" title="Next point ( ] )" onClick={() => select(sel + 1)}>›</button>
              <button type="button" className="btn ghost" title="Put this point back ( 0 )" onClick={zero}>Centre point</button>
            </div>
            <Note>
              Keys (with the editor focused): arrows move the point by one step, Shift × 4; <b>[</b> <b>]</b> or Tab pick the
              previous / next point; <b>0</b> puts it back; Esc deselects.
            </Note>
          </>
        )}
      </Group>

      <Advanced about="Lens distortion, curved screen"
        now={["barrel", "barrel_k2", "curve_edge_height", "curve_smile"].some((k) => g[k]) ? "In use" : ""}>
      <Group title="Lens">
        <Controls paths={["geometry.barrel", "geometry.barrel_k2", "geometry.lens_center_y"]} />
      </Group>
      <Group title="Curved screen">
        <Controls paths={["geometry.curve_edge_height", "geometry.curve_smile"]} />
      </Group>
      </Advanced>
      <Group title="Reset">
        <div className="buttons">
          <ConfirmButton label="Keystone" confirm="Click again to reset" onConfirm={() => patchNow({ points: K8.map(() => [0, 0]) })} />
          <ConfirmButton label="Fine grid" confirm="Click again to reset"
            onConfirm={() => patchNow({ grid: (g.grid || []).map((r: Pt[]) => r.map(() => [0, 0])) })} />
          <ConfirmButton label="Everything" confirm="Click again to reset"
            onConfirm={() => patchNow({ points: K8.map(() => [0, 0]), grid_cols: 0, grid_rows: 0, grid: [], barrel: 0, barrel_k2: 0,
              lens_center_y: 0, curve_edge_height: 0, curve_smile: 0, red_x: 0, red_y: 0, blue_x: 0, blue_y: 0, conv_cols: 0, conv_rows: 0, conv: [] })} />
        </div>
        <Note>Nothing here is kept after a restart until you press Save (top right). Patterns are never saved.</Note>
      </Group>
    </>
  );
}

function Convergence({ g, send, patchNow, redraw, zone, setZone, map }: {
  g: Obj; send: (k: string[]) => void; patchNow: (p: Obj) => Promise<void>; redraw: () => void;
  zone: number; setZone: (z: number) => void; map: React.RefObject<HTMLCanvasElement | null>;
}) {
  const C = g.conv_cols, R = g.conv_rows, on = C >= 2 && R >= 2 && Array.isArray(g.conv) && g.conv.length === R;
  const z = on ? Math.min(Math.max(zone, 0), C * R - 1) : -1;
  const cell: number[] | null = on && z >= 0 ? g.conv[Math.floor(z / C)][z % C] : null;
  const shift = (k: string, d: number) => {
    g[k] = Math.max(-4, Math.min(4, Math.round((g[k] + d) * 100) / 100));
    send([k]);
    redraw();
  };
  const selectZone = (k: number) => {
    setZone(k);
    g.pattern_focus = 1000 + k;
    send(["pattern_focus"]);
  };
  // A zone is always selected (and marked on the screen) while zones are on.
  useEffect(() => {
    if (on) selectZone(zone >= 0 && zone < C * R ? zone : Math.floor((C * R) / 2));
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [on, C, R]);

  useEffect(() => {
    const c = map.current;
    if (!c || !on) return;
    const ctx = c.getContext("2d")!;
    ctx.clearRect(0, 0, c.width, c.height);
    const [x0, y0] = toCanvas(c, [0, 0]), [x1, y1] = toCanvas(c, [1, 1]);
    ctx.fillStyle = cssVar("--scope-bg");
    ctx.fillRect(x0, y0, x1 - x0, y1 - y0);
    ctx.strokeStyle = cssVar("--plot-line");
    ctx.strokeRect(x0, y0, x1 - x0, y1 - y0);
    const S = 16; // drawn length per pixel of convergence (exaggerated)
    for (let j = 0; j < R; j++)
      for (let i = 0; i < C; i++) {
        const [x, y] = toCanvas(c, [i / (C - 1), j / (R - 1)]), v = g.conv[j][i], s = j * C + i === z;
        ctx.fillStyle = s ? cssVar("--plot-measure") : cssVar("--plot-mid");
        ctx.beginPath();
        ctx.arc(x, y, s ? 7 : 4, 0, Math.PI * 2);
        ctx.fill();
        ([[0, "#e5604f"], [2, "#6f96ff"]] as [number, string][]).forEach(([o, col]) => {
          if (!v[o] && !v[o + 1]) return;
          ctx.strokeStyle = col;
          ctx.lineWidth = 3;
          ctx.beginPath();
          ctx.moveTo(x, y);
          ctx.lineTo(x + v[o] * S, y + v[o + 1] * S);
          ctx.stroke();
          ctx.lineWidth = 1;
        });
      }
  });

  const whole: [string, string, string][] = [["red_x", "Red across", "+ moves red to the right"], ["red_y", "Red up / down", "+ moves red down"],
    ["blue_x", "Blue across", "+ moves blue to the right"], ["blue_y", "Blue up / down", "+ moves blue down"]];
  const sizeIdx = Math.max(0, CONV_SIZES.findIndex(([c, r]) => c === C && r === R));
  return (
    <>
      <Note>
        Shifts red and blue against green, in output pixels (quarter-pixel steps). Use the <b>convergence</b> pattern and
        stand close to the screen: adjust until the white lines show no coloured fringe.
      </Note>
      {whole.map(([k, n, h]) => (
        <Row key={k} name={n} help={h}>
          <button type="button" className="btn ghost" onClick={() => shift(k, -0.25)}>−</button>
          <NumberBox value={g[k]} min={-4} max={4} step={0.05} label={n} width={84}
            onCommit={(v) => { g[k] = Math.max(-4, Math.min(4, v)); send([k]); redraw(); }} />
          <button type="button" className="btn ghost" onClick={() => shift(k, 0.25)}>+</button>
        </Row>
      ))}
      <h4>Zones</h4>
      <Note>
        For panels that converge differently across the screen: extra shifts at points spread over the screen, blended
        between them and added to the shifts above. Set the whole picture first, then the zones that still show fringes.
      </Note>
      <Row name="Zone points" help="Columns × rows. Changing the size keeps the shifts already set.">
        <select aria-label="Zone points" value={sizeIdx}
          onChange={async (e) => { const [c, r] = CONV_SIZES[+e.target.value]; setZone(-1); await patchNow({ conv_cols: c, conv_rows: r }); }}>
          {CONV_SIZES.map(([c, r], i) => <option key={i} value={i}>{c ? `${c} × ${r}` : "Off"}</option>)}
        </select>
      </Row>
      {on && cell && (
        <>
          <canvas ref={map} className="geo" width={480} height={270} aria-label="Convergence zone points: click one to adjust it"
            onPointerDown={(ev) => {
              const c = map.current!, r = c.getBoundingClientRect();
              const mx = (ev.clientX - r.left) * (c.width / r.width), my = (ev.clientY - r.top) * (c.height / r.height);
              let best = 0, bd = 1e9;
              for (let j = 0; j < R; j++)
                for (let i = 0; i < C; i++) {
                  const [x, y] = toCanvas(c, [i / (C - 1), j / (R - 1)]), d = Math.hypot(x - mx, y - my);
                  if (d < bd) { bd = d; best = j * C + i; }
                }
              selectZone(best);
            }} />
          <p className="note"><b>Row {Math.floor(z / C) + 1}, column {(z % C) + 1}</b> · marked with a ring in the convergence pattern</p>
          {["Red across", "Red up / down", "Blue across", "Blue up / down"].map((n, i) => (
            <Row key={n} name={n}>
              <button type="button" className="btn ghost" onClick={() => { cell[i] = Math.max(-4, Math.min(4, Math.round((cell[i] - 0.25) * 100) / 100)); send(["conv"]); redraw(); }}>−</button>
              <NumberBox value={cell[i]} min={-4} max={4} step={0.05} label={n} width={84}
                onCommit={(v) => { cell[i] = Math.max(-4, Math.min(4, v)); send(["conv"]); redraw(); }} />
              <button type="button" className="btn ghost" onClick={() => { cell[i] = Math.max(-4, Math.min(4, Math.round((cell[i] + 0.25) * 100) / 100)); send(["conv"]); redraw(); }}>+</button>
            </Row>
          ))}
          <div className="buttons">
            <ConfirmButton label="This point" confirm="Click again to reset" onConfirm={() => { cell.fill(0); send(["conv"]); redraw(); }} />
            <ConfirmButton label="All zones" confirm="Click again to reset"
              onConfirm={() => { g.conv.forEach((r: number[][]) => r.forEach((p) => p.fill(0))); send(["conv"]); redraw(); }} />
          </div>
        </>
      )}
    </>
  );
}
