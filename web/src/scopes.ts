// SPDX-License-Identifier: GPL-3.0-or-later
// The scopes, drawn on canvases: waveform, tone curve, histogram, peak history.
// Colours come from the stylesheet's variables.
import { cssVar, nits, pq } from "./util";

export interface Waveform {
  columns: number;
  levels: number;
  mode: "max" | "luma" | "rgb" | "parade";
  scale: "source" | "display";
  top_nits: number;
  traces: string[];
  colour?: string;
  clipped: number[];
  black: number[];
  pixels_per_column: number;
}
export interface Curve {
  in_nits: number[];
  out_nits: number[];
  target_peak_nits: number;
  display_peak_nits: number;
}

const FONT = "500 19px Barlow, system-ui, sans-serif";
const b64 = (s: string) => Uint8Array.from(atob(s), (c) => c.charCodeAt(0));
// Densities lifted (gamma 0.6) so a few pixels still show; the gain scales them.
const LIFT = new Float32Array(256).map((_, i) => Math.pow(i / 255, 0.6) * 255);

function begin(cv: HTMLCanvasElement) {
  const ctx = cv.getContext("2d")!;
  ctx.clearRect(0, 0, cv.width, cv.height);
  ctx.font = FONT;
  ctx.textBaseline = "middle";
  return ctx;
}

function hline(ctx: CanvasRenderingContext2D, x0: number, x1: number, y: number, color: string, dash: number[] = []) {
  ctx.strokeStyle = color;
  ctx.setLineDash(dash);
  ctx.beginPath();
  ctx.moveTo(x0, Math.round(y) + 0.5);
  ctx.lineTo(x1, Math.round(y) + 0.5);
  ctx.stroke();
  ctx.setLineDash([]);
}

const TICKS = [0.1, 1, 10, 100, 1000, 10000];

export function drawWaveform(cv: HTMLCanvasElement, wf: Waveform, target: number | undefined, gain: number) {
  const ctx = begin(cv);
  const P = { l: 64, r: 14, t: 38, b: 14 };
  const W = cv.width - P.l - P.r, H = cv.height - P.t - P.b;
  const C = wf.columns, L = wf.levels, top = wf.top_nits;
  const parade = wf.mode === "parade";
  const tr = wf.traces.map((t) => b64(t).map((v) => LIFT[v]));
  const col = wf.colour ? b64(wf.colour) : null;
  // Theme colours outside the plot; the plot itself is always dark.
  const limit = cssVar("--limit"), measure = cssVar("--measure"), ink3 = cssVar("--ink3");
  const pLimit = cssVar("--plot-limit"), pMeasure = cssVar("--plot-measure");
  ctx.fillStyle = cssVar("--scope-bg");
  ctx.fillRect(P.l, P.t, W, H);

  // Traces into an image at the waveform's own resolution, then scaled.
  const panels = parade ? 3 : 1, gap = parade ? 2 : 0;
  const iw = C * panels + gap * (panels - 1);
  const img = ctx.createImageData(iw, L);
  const add = (x: number, l: number, r: number, g: number, b: number) => {
    const o = ((L - 1 - l) * iw + x) * 4;
    img.data[o] = Math.min(255, img.data[o] + r);
    img.data[o + 1] = Math.min(255, img.data[o + 1] + g);
    img.data[o + 2] = Math.min(255, img.data[o + 2] + b);
    img.data[o + 3] = 255;
  };
  const RGB: [number, number, number][] = [[240, 96, 80], [120, 220, 120], [110, 150, 255]];
  const PHOSPHOR: [number, number, number] = [244, 228, 200]; // warm cream
  for (let l = 0; l < L; l++)
    for (let c = 0; c < C; c++) {
      const i = l * C + c;
      if (wf.mode === "rgb") {
        const v = tr.map((t) => Math.min(1, (t[i] * gain) / 255));
        if (v[0] || v[1] || v[2]) add(c, l, 255 * v[0], 255 * v[1], 255 * v[2]);
      } else if (parade) {
        tr.forEach((t, k) => {
          const v = Math.min(1, (t[i] * gain) / 255);
          if (v) add(k * (C + gap) + c, l, RGB[k][0] * v, RGB[k][1] * v, RGB[k][2] * v);
        });
      } else {
        const v = Math.min(1, (tr[0][i] * gain) / 255);
        if (!v) continue;
        if (col) add(c, l, col[i * 3] * v, col[i * 3 + 1] * v, col[i * 3 + 2] * v);
        else add(c, l, PHOSPHOR[0] * v, PHOSPHOR[1] * v, PHOSPHOR[2] * v);
      }
    }
  const tmp = document.createElement("canvas");
  tmp.width = iw;
  tmp.height = L;
  tmp.getContext("2d")!.putImageData(img, 0, 0);
  ctx.imageSmoothingEnabled = true;
  ctx.drawImage(tmp, P.l, P.t, W, H);

  // Axis: nits on the left, PQ-spaced.
  const Y = (n: number) => P.t + H - (pq(Math.max(n, 0)) / pq(top)) * H;
  ctx.textAlign = "right";
  ctx.fillStyle = ink3;
  TICKS.filter((v) => v < top * 0.9).forEach((v) => {
    hline(ctx, P.l, P.l + W, Y(v), "rgba(230,237,246,0.08)", [2, 4]);
    ctx.fillText(nits(v), P.l - 8, Y(v));
  });
  ctx.fillText(nits(top), P.l - 8, P.t);
  ctx.textAlign = "left";
  if (wf.scale === "display") {
    // The top of this scale is the display's peak: anything there is clipped.
    hline(ctx, P.l, P.l + W, P.t, pLimit);
    ctx.fillStyle = limit;
    ctx.fillText(`display peak ${nits(top)} nits`, P.l, P.t - 17);
    ctx.fillStyle = ink3;
    ctx.textAlign = "right";
    ctx.fillText("as shown", P.l + W, P.t - 17);
  } else {
    ctx.fillStyle = ink3;
    ctx.fillText("source signal", P.l, P.t - 17);
    if (target) {
      hline(ctx, P.l, P.l + W, Y(target), pMeasure, [6, 4]);
      ctx.fillStyle = measure;
      ctx.textAlign = "right";
      ctx.fillText(`fitted peak ${nits(target)}`, P.l + W, P.t - 17);
    }
  }
  ctx.textAlign = "left";
  if (parade) {
    ctx.fillStyle = ink3;
    ["R", "G", "B"].forEach((ch, k) => ctx.fillText(ch, P.l + 6 + (k * W) / 3, P.t + 12));
  }

  // Edge ticks: pixels at the top of the scale (orange) and at black (blue).
  const per = Math.max(1, wf.pixels_per_column || 1);
  const ticks = (arr: number[], y: number, color: string) => {
    ctx.fillStyle = color;
    for (let k = 0; k < panels; k++)
      arr.forEach((v, c) => {
        if (!v) return;
        const x = P.l + ((k * (C + gap) + c) * W) / iw;
        ctx.globalAlpha = Math.min(1, 0.3 + Math.sqrt(v / per));
        ctx.fillRect(x, y, Math.max(1.5, W / iw), 4);
      });
    ctx.globalAlpha = 1;
  };
  ticks(wf.clipped, P.t - 5, limit);
  ticks(wf.black, P.t + H + 2, measure);
}

export function drawCurve(cv: HTMLCanvasElement, c: Curve) {
  const ctx = begin(cv);
  const P = { l: 58, r: 16, t: 16, b: 36 };
  const W = cv.width - P.l - P.r, H = cv.height - P.t - P.b;
  const ymax = c.display_peak_nits * 1.25;
  const xl = Math.log10(0.01), xh = Math.log10(10000), yl = Math.log10(0.01), yh = Math.log10(ymax);
  const X = (v: number) => P.l + ((Math.log10(Math.max(v, 0.01)) - xl) / (xh - xl)) * W;
  const Y = (v: number) => P.t + H - ((Math.log10(Math.max(v, 0.01)) - yl) / (yh - yl)) * H;
  const ink3 = cssVar("--ink3"), limit = cssVar("--limit");
  const pLimit = cssVar("--plot-limit"), pMeasure = cssVar("--plot-measure"), pMid = cssVar("--plot-mid");
  ctx.fillStyle = cssVar("--scope-bg");
  ctx.fillRect(P.l, P.t, W, H);
  ctx.fillStyle = ink3;
  ctx.textAlign = "center";
  [0.1, 1, 10, 100, 1000, 10000].forEach((v) => {
    ctx.strokeStyle = "rgba(230,237,246,0.08)";
    ctx.setLineDash([2, 4]);
    ctx.beginPath();
    ctx.moveTo(X(v), P.t);
    ctx.lineTo(X(v), P.t + H);
    ctx.stroke();
    ctx.setLineDash([]);
    ctx.fillText(nits(v), X(v), cv.height - 16);
  });
  ctx.textAlign = "right";
  [0.1, 1, 10, 100].filter((v) => v < c.display_peak_nits * 0.8).forEach((v) => {
    hline(ctx, P.l, P.l + W, Y(v), "rgba(230,237,246,0.08)", [2, 4]);
    ctx.fillText(nits(v), P.l - 8, Y(v));
  });
  // As mastered (1:1), the display's peak, the fitted peak.
  ctx.strokeStyle = pMid;
  ctx.setLineDash([3, 5]);
  ctx.beginPath();
  ctx.moveTo(X(0.01), Y(0.01));
  ctx.lineTo(X(ymax), Y(ymax));
  ctx.stroke();
  ctx.setLineDash([]);
  hline(ctx, P.l, P.l + W, Y(c.display_peak_nits), pLimit, [1, 3]);
  ctx.fillStyle = limit;
  ctx.fillText(nits(c.display_peak_nits), P.l - 8, Y(c.display_peak_nits));
  ctx.strokeStyle = pMeasure;
  ctx.setLineDash([6, 4]);
  ctx.beginPath();
  ctx.moveTo(X(c.target_peak_nits), P.t);
  ctx.lineTo(X(c.target_peak_nits), P.t + H);
  ctx.stroke();
  ctx.setLineDash([]);
  // The curve.
  ctx.strokeStyle = pLimit;
  ctx.lineWidth = 3;
  ctx.beginPath();
  c.in_nits.forEach((x, i) => (i ? ctx.lineTo(X(x), Y(c.out_nits[i])) : ctx.moveTo(X(x), Y(c.out_nits[i]))));
  ctx.stroke();
  ctx.lineWidth = 1;
}

export function drawHist(cv: HTMLCanvasElement, hist: number[], target: number) {
  const ctx = begin(cv);
  const P = { l: 20, r: 16, t: 12, b: 34 };
  const W = cv.width - P.l - P.r, H = cv.height - P.t - P.b;
  ctx.fillStyle = cssVar("--scope-bg");
  ctx.fillRect(P.l, P.t, W, H);
  if (!hist || !hist.length) return;
  const mx = Math.max(...hist.slice(1), 1);
  const bw = W / hist.length;
  const limit = cssVar("--plot-limit"), body = cssVar("--plot-measure");
  hist.forEach((v, i) => {
    if (!v) return;
    const h = (Math.log1p(v) / Math.log1p(mx)) * H;
    ctx.fillStyle = (i + 0.5) / hist.length > pq(target) ? limit : body;
    ctx.fillRect(P.l + i * bw, P.t + H - h, Math.max(bw - 1, 1), h);
  });
  ctx.fillStyle = cssVar("--ink3");
  ctx.textAlign = "center";
  TICKS.forEach((v) => ctx.fillText(nits(v), P.l + pq(v) * W, cv.height - 15));
}

export interface HistoryPoint {
  t: number;
  peak: number;
  target: number;
  cut: boolean;
}

export function drawHistory(cv: HTMLCanvasElement, history: HistoryPoint[]) {
  const ctx = begin(cv);
  const P = { l: 58, r: 16, t: 12, b: 16 };
  const W = cv.width - P.l - P.r, H = cv.height - P.t - P.b;
  ctx.fillStyle = cssVar("--scope-bg");
  ctx.fillRect(P.l, P.t, W, H);
  if (history.length < 2) return;
  const t1 = history[history.length - 1].t, t0 = t1 - 20, yl = 1, yh = 4;
  const X = (t: number) => P.l + ((t - t0) / 20) * W;
  const Y = (v: number) => P.t + H - ((Math.log10(Math.max(v, 10)) - yl) / (yh - yl)) * H;
  ctx.fillStyle = cssVar("--ink3");
  ctx.textAlign = "right";
  [10, 100, 1000, 10000].forEach((v) => {
    hline(ctx, P.l, P.l + W, Y(v), "rgba(230,237,246,0.08)", [2, 4]);
    ctx.fillText(nits(v), P.l - 8, Y(v));
  });
  ctx.fillStyle = cssVar("--plot-measure");
  history.forEach((h) => h.cut && ctx.fillRect(X(h.t) - 1, P.t, 2, H));
  const line = (key: "peak" | "target", color: string, w: number) => {
    ctx.strokeStyle = color;
    ctx.lineWidth = w;
    ctx.beginPath();
    history.forEach((h, i) => (i ? ctx.lineTo(X(h.t), Y(h[key])) : ctx.moveTo(X(h.t), Y(h[key]))));
    ctx.stroke();
    ctx.lineWidth = 1;
  };
  line("peak", cssVar("--plot-mid"), 1.5);
  line("target", cssVar("--plot-limit"), 3);
}
