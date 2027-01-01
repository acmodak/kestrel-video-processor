// SPDX-License-Identifier: GPL-3.0-or-later
// Where a picture lands on the screen, for the preview on the Shape page: the
// same rules as compute_placement() in src/geometry/placement.cpp (keep the two
// in step; web/test/placement.test.ts holds values from the engine's code).
// Works in shapes only: no subtitles, no geometry correction. An anamorphic
// lens changes nothing here, since its squeeze and its stretch cancel out.

export interface Rect { x0: number; y0: number; x1: number; y1: number }

export interface ShapeSettings {
  screen_aspect: number;
  projector_zoom?: boolean; // films fill the panel, whatever the screen: see throughPanel
  anamorphic_factor?: number;
  mode: string; // fit | fill_height | fill_width | nls | crop_fill
  vertical_anchor: string; // center | top | bottom
  auto_detect: boolean;
  nls_strength: number;
  nls_center: number;
  nls_squeeze: number;
  nls_crop: number;
}

export interface ShapeResult {
  dst: Rect; // where the picture is seen, on a screen `screen_aspect` wide and 1 high
  /** The part of the film's picture that is lost, 0 to 1. */
  lost: number;
  /** A point of the film's picture (0 to 1 each way; outside it for black) to
   * the screen. Not clipped: a point outside `dst` is cut off. */
  map: (u: number, v: number) => [number, number];
  /** Stretched out of shape. */
  stretched: boolean;
}

const clamp = (v: number, a: number, b: number) => Math.min(b, Math.max(a, v));
const MIN_EDGE = 0.3;

/** NlsCurve: 0..1 across the picture to 0..1 across the screen. */
export function nlsCurve(expansion: number, center: number, strength: number, n = 256): (s: number) => number {
  if (Math.abs(expansion - 1) <= 1e-4 || expansion <= 0) return (s) => s;
  const c = clamp(center, 0, 0.95);
  let kc = 1 - clamp(strength, 0, 1) * (1 - 1 / expansion), ke = 1;
  const w = (s: number) => {
    const d = Math.abs(s - 0.5) * 2;
    if (d <= c) return 0;
    const t = clamp((d - c) / (1 - c), 0, 1);
    return t * t * (3 - 2 * t);
  };
  let iw = 0;
  const m = 2048;
  for (let i = 0; i < m; i++) iw += w((i + 0.5) / m) / m;
  if (iw <= 1e-6) kc = 1;
  else {
    ke = kc + (1 - kc) / iw;
    if (ke < MIN_EDGE) {
      const a = 1 / iw;
      kc = (a - MIN_EDGE) / (a - 1);
      ke = MIN_EDGE;
    }
  }
  const slope = (s: number) => kc + (ke - kc) * w(s);
  const f = [0];
  for (let i = 1; i < n; i++) {
    const a = (i - 1) / (n - 1), b = i / (n - 1);
    f.push(f[i - 1] + ((b - a) / 6) * (slope(a) + 4 * slope((a + b) / 2) + slope(b)));
  }
  const end = f[n - 1];
  return (s) => {
    const x = clamp(s, 0, 1) * (n - 1), i = Math.min(Math.floor(x), n - 2);
    return (f[i] + (f[i + 1] - f[i]) * (x - i)) / end;
  };
}

/** The size in pixels of what is sent to the display: a projector's panel. */
export interface Panel { width: number; height: number }

/** The settings as the engine uses them on this panel: with projector_zoom the
 * panel (seen through the lens, if any) is the shape to fill, always whole. */
export function throughPanel<T extends ShapeSettings>(a: T, p: Panel): T {
  if (!a.projector_zoom) return a;
  return { ...a, screen_aspect: (p.width / p.height) * Math.max(a.anamorphic_factor || 1, 1), mode: "fit" };
}

/** The whole panel as it is seen, in the screen's own units (the screen is
 * `screen_aspect` wide and 1 high). Give it the result of throughPanel. */
export function panelRect(a: ShapeSettings, p: Panel): Rect {
  const S = a.screen_aspect, seen = (p.width / p.height) * Math.max(a.anamorphic_factor || 1, 1);
  if (seen >= S) return { x0: (S - seen) / 2, y0: 0, x1: (S + seen) / 2, y1: 1 };
  const h = S / seen; // rows left over: where depends on the vertical position
  const y0 = a.vertical_anchor === "top" ? 0 : a.vertical_anchor === "bottom" ? 1 - h : (1 - h) / 2;
  return { x0: 0, y0, x1: S, y1: y0 + h };
}

/** How many of the panel's pixels a picture placed at `dst` uses. */
export function pixelsUsed(dst: Rect, panel: Rect, p: Panel): Panel {
  return {
    width: Math.round(((dst.x1 - dst.x0) / (panel.x1 - panel.x0)) * p.width),
    height: Math.round(((dst.y1 - dst.y0) / (panel.y1 - panel.y0)) * p.height),
  };
}

/** Largest rectangle of a shape inside the screen, centred. */
function fitRect(aspect: number, S: number): Rect {
  if (S > aspect) return { x0: (S - aspect) / 2, y0: 0, x1: (S + aspect) / 2, y1: 1 };
  const h = S / aspect;
  return { x0: 0, y0: (1 - h) / 2, x1: S, y1: (1 + h) / 2 };
}

/**
 * @param film   the shape of the picture itself (without its black bars)
 * @param shown  the shape Kestrel works with: `film`, or the locked one
 * @param locked a lock is on, so `shown` counts even with detection off
 */
export function placeShape(film: number, shown: number, locked: boolean, a: ShapeSettings): ShapeResult {
  const S = a.screen_aspect;
  // Films come in a 16:9 frame unless they are wider or narrower files.
  const frame = Math.min(film, 16 / 9);
  let r = a.auto_detect || locked ? shown : frame;
  if (a.mode === "nls") r = Math.max(r, frame); // black outside the frame is not stretched
  // The content in the picture's own coordinates: full width, centred.
  let cx0 = 0, cx1 = 1, cy0 = 0.5 - film / r / 2, cy1 = 0.5 + film / r / 2;

  let dst: Rect;
  let fx = (s: number) => s, fy = (s: number) => s;
  let stretched = false;
  const byHeight = { x0: (S - r) / 2, y0: 0, x1: (S + r) / 2, y1: 1 };
  const byWidth = { x0: 0, y0: (1 - S / r) / 2, x1: S, y1: (1 + S / r) / 2 };
  if (a.mode === "fill_height") dst = byHeight;
  else if (a.mode === "fill_width") dst = byWidth;
  else if (a.mode === "crop_fill") dst = r > S ? byHeight : byWidth;
  else if (a.mode === "nls" && (r < S * (1 - 1e-3) || r > S * (1 + 1e-3))) {
    const narrower = r < S;
    dst = { x0: 0, y0: 0, x1: S, y1: 1 };
    const crop = clamp(a.nls_crop, 0, Math.max(narrower ? 1 - r / S : 1 - S / r, 0));
    let ca: number;
    if (narrower) {
      const cut = (cy1 - cy0) * crop;
      cy0 += cut / 2;
      cy1 -= cut / 2;
      ca = r / (1 - crop);
    } else {
      cx0 += crop / 2;
      cx1 -= crop / 2;
      ca = r * (1 - crop);
    }
    const ratio = narrower ? S / ca : ca / S;
    if (ratio > 1 + 1e-4) {
      stretched = true;
      const share = clamp(a.nls_squeeze, 0, 1);
      const grow = nlsCurve(Math.pow(ratio, 1 - share), a.nls_center, a.nls_strength);
      const shrink = share > 0 ? nlsCurve(1 / Math.pow(ratio, share), a.nls_center, a.nls_strength) : (s: number) => s;
      fx = narrower ? grow : shrink;
      fy = narrower ? shrink : grow;
    }
  } else dst = fitRect(r, S);

  const h = dst.y1 - dst.y0;
  if (h < 1 - 1e-3 && a.mode !== "crop_fill") {
    if (a.vertical_anchor === "top") dst = { ...dst, y0: 0, y1: h };
    else if (a.vertical_anchor === "bottom") dst = { ...dst, y0: 1 - h, y1: 1 };
  }

  const D = dst;
  const map = (u: number, v: number): [number, number] => {
    const s = (u - cx0) / (cx1 - cx0), t = (v - cy0) / (cy1 - cy0);
    // Outside the content only a plain picture goes on; a stretched one ends there.
    return [D.x0 + (D.x1 - D.x0) * (stretched ? fx(s) : s), D.y0 + (D.y1 - D.y0) * (stretched ? fy(t) : t)];
  };
  // What is seen: the content, the picture and the screen, all at once.
  const back = (p: number, d0: number, d1: number, c0: number, c1: number) => c0 + ((p - d0) / (d1 - d0)) * (c1 - c0);
  const u0 = Math.max(0, back(Math.max(D.x0, 0), D.x0, D.x1, cx0, cx1)), u1 = Math.min(1, back(Math.min(D.x1, S), D.x0, D.x1, cx0, cx1));
  const v0 = Math.max(0, back(Math.max(D.y0, 0), D.y0, D.y1, cy0, cy1)), v1 = Math.min(1, back(Math.min(D.y1, 1), D.y0, D.y1, cy0, cy1));
  const [x0, y0] = map(u0, v0), [x1, y1] = map(u1, v1);
  return { dst: { x0, y0, x1, y1 }, lost: clamp(1 - (u1 - u0) * (v1 - v0), 0, 1), map, stretched };
}
