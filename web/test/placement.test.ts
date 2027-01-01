// SPDX-License-Identifier: GPL-3.0-or-later
// The Shape page's drawing against compute_placement(): the values in
// placement.json came from src/geometry/placement.cpp. Run with: npm test
// (Node 22.18 or newer).
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { panelRect, pixelsUsed, placeShape, throughPanel } from "../src/placement.ts";

// screen, mode, film, lock (0 none), variant, seen x0 y0 x1 y1, lost, a point of
// the picture (u, v) and where it lands (x, y).
type Case = [number, string, number, number, number, number, number, number, number, number, number, number, number, number];
const CASES: Case[] = JSON.parse(readFileSync(new URL("./placement.json", import.meta.url), "utf8"));
const NLS = [
  { vertical_anchor: "center", nls_crop: 0, nls_squeeze: 0.3, nls_strength: 0.5, nls_center: 0.6 },
  { vertical_anchor: "bottom", nls_crop: 0.1, nls_squeeze: 0.6, nls_strength: 0.8, nls_center: 0.4 },
];

test("the drawing places a picture where the engine does", () => {
  assert.equal(CASES.length, 270);
  for (const [screen_aspect, mode, film, lock, variant, x0, y0, x1, y1, lost, u, v, x, y] of CASES) {
    const p = placeShape(film, lock || film, !!lock, { screen_aspect, mode, auto_detect: true, ...NLS[variant] });
    const got = [p.dst.x0, p.dst.y0, p.dst.x1, p.dst.y1, p.lost, ...p.map(u, v)];
    [x0, y0, x1, y1, lost, x, y].forEach((want, i) =>
      assert.ok(Math.abs(got[i] - want) < 0.001, `${mode} ${film} on ${screen_aspect}, lock ${lock}, value ${i}: ${got[i]}, engine ${want}`));
  }
});

test("detection off uses the whole 16:9 frame", () => {
  const a = { screen_aspect: 2.4, mode: "fit", auto_detect: false, ...NLS[0] };
  const p = placeShape(2.39, 2.39, false, a);
  assert.ok(p.dst.x0 > 0.3 && p.dst.y0 > 0.1); // black on all sides
  assert.ok(placeShape(2.39, 2.39, true, a).dst.x0 < 0.01); // a lock still counts
});

// The same cases as placement_17x9_panel_* and placement_projector_zoom_* in
// tests/test_placement.cpp.
test("how much of the panel a film uses", () => {
  const dci = { width: 4096, height: 2160 }, uhd = { width: 3840, height: 2160 };
  const base = { mode: "fit", auto_detect: true, ...NLS[0], vertical_anchor: "center" };
  const use = (film: number, panel: typeof dci, s: object) => {
    const a = throughPanel({ ...base, screen_aspect: 16 / 9, ...s }, panel);
    const u = pixelsUsed(placeShape(film, film, false, a).dst, panelRect(a, panel), panel);
    return [u.width, u.height];
  };
  const close = (got: number[], want: number[]) =>
    got.forEach((v, i) => assert.ok(Math.abs(v - want[i]) <= 1, `${got} instead of ${want}`));
  close(use(2.4, dci, {}), [3840, 1600]);
  close(use(2.4, dci, { screen_aspect: 2.4, anamorphic_factor: 1.25 }), [4096, 2133]);
  close(use(2.4, dci, { screen_aspect: 2.4, anamorphic_factor: 1.33 }), [3898, 2160]);
  close(use(2.4, dci, { screen_aspect: 2.4, projector_zoom: true, mode: "nls" }), [4096, 1707]);
  close(use(16 / 9, dci, { screen_aspect: 2.4, projector_zoom: true }), [3840, 2160]);
  close(use(2.4, uhd, { projector_zoom: true }), [3840, 1600]);
});

test("unused rows follow the vertical position", () => {
  const a = { screen_aspect: 2.4, mode: "fit", auto_detect: true, ...NLS[0] }, p = { width: 3840, height: 2160 };
  assert.equal(panelRect({ ...a, vertical_anchor: "top" }, p).y0, 0);
  assert.ok(Math.abs(panelRect({ ...a, vertical_anchor: "bottom" }, p).y1 - 1) < 1e-9);
});
