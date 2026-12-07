// SPDX-License-Identifier: GPL-3.0-or-later
/* eslint-disable @typescript-eslint/no-explicit-any */

export type Obj = Record<string, any>;

export const get = (obj: Obj | undefined, path: string): any =>
  path.split(".").reduce<any>((o, k) => (o == null ? o : o[k]), obj);

export function patchFor(path: string, value: unknown): Obj {
  const keys = path.split(".");
  const out: Obj = {};
  let o = out;
  keys.slice(0, -1).forEach((k) => (o = o[k] = {}));
  o[keys[keys.length - 1]] = value;
  return out;
}

export function setPath(obj: Obj, path: string, value: unknown): Obj {
  const keys = path.split(".");
  const out = { ...obj };
  let o: Obj = out;
  keys.slice(0, -1).forEach((k) => {
    o[k] = { ...(o[k] || {}) };
    o = o[k];
  });
  o[keys[keys.length - 1]] = value;
  return out;
}

export const clone = <T>(v: T): T => JSON.parse(JSON.stringify(v));

export function niceStep(min: number, max: number): number {
  const r = max - min;
  return r <= 1 ? 0.01 : r <= 20 ? 0.05 : r <= 500 ? 1 : 10;
}

export function fmt(v: unknown): string {
  if (typeof v !== "number") return String(v ?? "");
  if (Number.isInteger(v)) return String(v);
  const d = Math.abs(v) >= 1000 ? 0 : Math.abs(v) >= 100 ? 2 : 3;
  return v.toFixed(d).replace(/(\.\d*?)0+$/, "$1").replace(/\.$/, "");
}

export const nits = (v: number) => (v >= 1000 ? (v / 1000).toFixed(1) + "k" : v >= 10 ? v.toFixed(0) : v.toFixed(1));

// nits -> PQ signal (SMPTE ST 2084)
export function pq(n: number): number {
  const m1 = 2610 / 16384, m2 = (2523 / 4096) * 128, c1 = 3424 / 4096, c2 = (2413 / 4096) * 32, c3 = (2392 / 4096) * 32;
  const y = Math.pow(Math.max(n, 0) / 10000, m1);
  return Math.pow((c1 + c2 * y) / (1 + c3 * y), m2);
}

export const cssVar = (name: string) => getComputedStyle(document.documentElement).getPropertyValue(name).trim();

export const errMsg = (e: unknown) => (e instanceof Error ? e.message : String(e));
