// SPDX-License-Identifier: GPL-3.0-or-later
// HTTP server: the web UI plus a REST API in front of kestreld's control
// socket. The Node/TypeScript port of ui/kestrel_ui/server.py; the API is the
// same (docs: the top of server.py), and server/test/contract.test.ts runs one
// test suite against both servers.
//
// Ported so far: sign-in and password, status, scopes, settings, schema, save,
// revert, layers (without the base), remote keys, seek and pause, compare hold and capture, projector,
// debug commands, logs and the log download, and the web UI's files. Still only in the Python
// server (answered here with 501): base settings, backups, profiles, LUTs, room
// control and the automation server, daily log files, remote-debugging access.

import { createServer, type IncomingMessage, type Server, type ServerResponse } from "node:http";
import { randomBytes } from "node:crypto";
import { readFileSync, realpathSync, rmSync, statSync } from "node:fs";
import { dirname, extname, join, resolve, sep } from "node:path";
import { Auth, type Headers } from "./auth.ts";
import { EngineClient, EngineError, type Reply } from "./engine.ts";
import * as logs from "./logs.ts";
import { encodeRgb } from "./png.ts";

export const VERSION: string = JSON.parse(
  readFileSync(new URL("../package.json", import.meta.url), "utf8")).version;

const log = logs.get("server");
const slog = logs.get("settings");

const WAVEFORMS = new Set(["max", "luma", "rgb", "parade"]);
const SCALES = new Set(["source", "display"]);
const DEBUG_CMDS = new Set(["bypass", "trace", "tap", "freeze", "step"]);
const KEYS = new Set(["menu", "info", "up", "down", "left", "right", "ok", "back", "osd",
  "profiles", "patterns", "save", "undo"]);
const SEEK_LIMIT = 7 * 24 * 3600; // seconds; anything longer is a mistake
const NOT_YET = new Set(["base", "backups", "profiles", "luts", "room", "remote-debug", "load", "system", "shares"]);
const JSON_LIMIT = 1 << 20;
const LUT_LIMIT = 64 << 20; // same as luts.py MAX_BYTES
const MIME: Record<string, string> = {
  ".html": "text/html", ".js": "text/javascript", ".mjs": "text/javascript", ".css": "text/css",
  ".json": "application/json", ".svg": "image/svg+xml", ".png": "image/png", ".jpg": "image/jpeg",
  ".ico": "image/vnd.microsoft.icon", ".woff2": "font/woff2", ".woff": "font/woff", ".txt": "text/plain",
  ".map": "application/json", ".webmanifest": "application/manifest+json",
};

/** The engine answered, but said no (bad setting, unknown command...): HTTP 400. */
export class EngineRefused extends Error {}

type Json = unknown;
type Result = [number, Json];
type Query = URLSearchParams;

const isObject = (v: unknown): v is Record<string, unknown> =>
  typeof v === "object" && v !== null && !Array.isArray(v);

/** {"to": s} (from the start) or {"by": s} (from here) -> engine args, or null. */
export function seekArgs(body: unknown): { to: number } | { by: number } | null {
  if (!isObject(body) || ("to" in body) === ("by" in body)) return null;
  const k = "to" in body ? "to" : "by";
  const v = body[k];
  if (typeof v !== "number" || !Number.isFinite(v) || Math.abs(v) > SEEK_LIMIT) return null;
  if (k === "to" && v < 0) return null;
  return k === "to" ? { to: v } : { by: v };
}

/** A query value as Python's parse_qs gives it: empty values count as missing. */
function q(query: Query, key: string, dflt: string): string {
  const v = query.get(key);
  return v ? v : dflt;
}

const digits = (s: string) => /^\d+$/.test(s);

/** Setting paths in a JSON patch, for the log (values are not logged). */
function paths(patch: Record<string, unknown>, prefix = ""): string[] {
  return Object.entries(patch).flatMap(([k, v]) =>
    isObject(v) ? paths(v, `${prefix}${k}.`) : [`${prefix}${k}`]);
}

/** JSON with sorted keys, indented by one, like Python's json.dumps(indent=1, sort_keys=True). */
function sortedJson(v: unknown): string {
  const sort = (x: unknown): unknown =>
    Array.isArray(x) ? x.map(sort)
      : isObject(x) ? Object.fromEntries(Object.keys(x).sort().map((k) => [k, sort(x[k])])) : x;
  return JSON.stringify(sort(v), null, 1);
}

const p2 = (n: number) => String(n).padStart(2, "0");
function stamp(d: Date, withZone = false): string {
  const s = `${d.getFullYear()}-${p2(d.getMonth() + 1)}-${p2(d.getDate())} ` +
    `${p2(d.getHours())}:${p2(d.getMinutes())}:${p2(d.getSeconds())}`;
  if (!withZone) return s;
  const zone = new Intl.DateTimeFormat("en-US", { timeZoneName: "short" })
    .formatToParts(d).find((p) => p.type === "timeZoneName")?.value;
  return zone ? `${s} ${zone}` : s;
}

export function previewSrc(w: number, h: number, rgb: Uint8Array): string {
  // PNG only for now. The Python server sends JPEG when Pillow is installed;
  // here the plan is for the engine to send JPEG itself.
  return "data:image/png;base64," + encodeRgb(w, h, rgb).toString("base64");
}

export class Api {
  readonly engine: EngineClient;
  readonly auth: Auth;

  constructor(engine: EngineClient, auth: Auth) {
    this.engine = engine;
    this.auth = auth;
  }

  async call(cmd: string, args: Record<string, unknown> = {}): Promise<Reply> {
    const r = await this.engine.call(cmd, args);
    if (!r.ok) throw new EngineRefused(typeof r.error === "string" ? r.error : "engine error");
    return r;
  }

  async layers() {
    const r = await this.call("get_settings");
    return { unsaved: Boolean(r.unsaved), base: false, base_differs: [] as string[] };
  }

  async logs(engineAfter = 0, uiAfter = 0) {
    const [ui, uiLast] = logs.ring.recent(uiAfter);
    const out: Record<string, unknown> = { ui, ui_last: uiLast, engine: [], engine_last: engineAfter, level: "" };
    try {
      const r = await this.call("log", { after: engineAfter });
      out.engine = r.lines ?? [];
      out.engine_last = r.last ?? engineAfter;
      out.level = r.level ?? "";
    } catch (e) {
      out.engine_error = (e as Error).message; // engine stopped: the UI's own lines still help
    }
    return out;
  }

  /** Both logs and the status, as text for a bug report. No settings
   * (they can hold the projector's password). */
  async logsText(): Promise<string> {
    const line = (e: logs.LogLine, src: string) => {
      const ms = String(Math.floor((e.time % 1) * 1000)).padStart(3, "0");
      return `${stamp(new Date(e.time * 1000))}.${ms} ${src.padEnd(6)} ${e.level.padEnd(5)} ` +
        `${e.module.padEnd(9)} ${e.message}`;
    };
    const out = [`Kestrel logs, ${stamp(new Date(), true)}, kestrel-ui ${VERSION} (Node)`, ""];
    try {
      const st = (await this.call("status")).status;
      out.push("Status:", sortedJson(st).slice(0, 20000), "");
    } catch (e) {
      out.push(`Status: engine not reachable (${(e as Error).message})`, "");
    }
    const r = await this.logs();
    const merged = [
      ...(r.engine as logs.LogLine[]).map((e) => [e.time, line(e, "engine")] as const),
      ...(r.ui as logs.LogLine[]).map((e) => [e.time, line(e, "ui")] as const),
    ].sort((a, b) => a[0] - b[0] || (a[1] < b[1] ? -1 : a[1] > b[1] ? 1 : 0));
    out.push("Log (engine and web UI, oldest first):", ...merged.map((m) => m[1]));
    if (r.engine_error) out.push(`(engine log not available: ${r.engine_error})`);
    return out.join("\n") + "\n";
  }

  /** The comparison on the screen as a PNG. The engine writes it next to its
   *  socket, a folder both may use; it is not kept. */
  async captureCompare(waitMs = 20000): Promise<{ name: string; png: Buffer }> {
    const file = join(dirname(resolve(this.engine.path)), `compare-${randomBytes(8).toString("hex")}.png`);
    await this.call("compare_capture", { path: file });
    const end = Date.now() + waitMs;
    let st: Reply;
    for (;;) {
      st = await this.call("compare_capture_status");
      if (st.state === "done" && st.path === file) break;
      if (st.state === "failed") throw new EngineRefused(st.error || "the picture could not be saved");
      if (st.path !== file || Date.now() > end) throw new EngineRefused("saving the picture took too long; try again");
      await new Promise((r) => setTimeout(r, 100));
    }
    let png: Buffer;
    try {
      png = readFileSync(file);
    } finally {
      rmSync(file, { force: true });
    }
    const mode = ["original", "held", "motion", "upscaler"].includes(String(st.mode)) ? st.mode : "compare";
    const d = new Date();
    const name = `kestrel-compare-${mode}${st.hdr ? "-hdr10" : ""}-${d.getFullYear()}${p2(d.getMonth() + 1)}` +
      `${p2(d.getDate())}-${p2(d.getHours())}${p2(d.getMinutes())}${p2(d.getSeconds())}.png`;
    return { name, png };
  }

  async handle(method: string, path: string, body: unknown, query: Query = new URLSearchParams()): Promise<Result> {
    const parts = path.replace(/^\/+|\/+$/g, "").split("/").slice(1).map(decodeURIComponent); // drop "api"
    if (!parts.length) return [404, { error: "not found" }];
    const head = parts[0];
    const n = parts.length;

    if (head === "logs" && n === 1 && method === "GET") {
      const int = (k: string) => (digits(q(query, k, "0")) ? Number(q(query, k, "0")) : 0);
      return [200, await this.logs(int("engine_after"), int("ui_after"))];
    }
    if (head === "logs" && n >= 2 && parts[1] === "files") {
      return [501, { error: "daily log files are not in the Node server yet" }];
    }
    if (method === "GET" && head === "status") return [200, (await this.call("status")).status];
    if (method === "GET" && head === "scopes") {
      const wf = q(query, "waveform", "max");
      const sc = q(query, "scale", "source");
      const aw = q(query, "analysis", "0");
      const pws = q(query, "preview", "320");
      const pw = digits(pws) ? Math.min(Math.max(Number(pws), 64), 1280) : 320;
      const r: Record<string, unknown> = await this.call("scopes", {
        preview_width: pw, waveform: WAVEFORMS.has(wf) ? wf : "max", scale: SCALES.has(sc) ? sc : "source",
        colour: q(query, "colour", "0") === "1", analysis_width: digits(aw) ? Number(aw) : 0,
      });
      const p = r.preview as { width: number; height: number; rgb_b64?: string; rgb?: number[] } | undefined;
      delete r.preview;
      delete r.ok;
      if (p) {
        const rgb = p.rgb_b64 !== undefined ? Buffer.from(p.rgb_b64, "base64") : Uint8Array.from(p.rgb ?? []);
        r.preview = { width: p.width, height: p.height, src: previewSrc(p.width, p.height, rgb) };
      }
      return [200, r];
    }
    if (head === "settings") {
      if (method === "GET") return [200, (await this.call("get_settings")).settings];
      if (method === "POST") {
        if (!isObject(body)) return [400, { error: "expected a JSON object" }];
        slog.debug(`changed: ${paths(body).join(", ").slice(0, 300)}`);
        return [200, (await this.call("set_settings", { patch: body })).settings];
      }
    }
    if (method === "GET" && head === "schema") return [200, (await this.call("schema")).schema];
    if (method === "GET" && head === "inputs" && n === 1) return [200, (await this.call("inputs")).inputs];
    if (method === "POST" && head === "save") {
      const scope = isObject(body) ? (body.scope ?? "input") : "input";
      if (scope !== "input" && scope !== "all") return [400, { error: "scope must be input or all" }];
      // all: the selected virtual input's changes become shared.
      await this.call("save", scope === "all" ? { scope } : {});
      slog.info(`settings saved${scope === "all" ? " for all inputs" : ""}`);
      return [200, { saved: true }];
    }
    if (method === "POST" && head === "revert") {
      slog.info("unsaved changes reverted");
      return [200, (await this.call("revert")).settings];
    }
    if (method === "GET" && head === "layers") return [200, await this.layers()];
    if (NOT_YET.has(head)) return [501, { error: `/api/${head} is not in the Node server yet` }];
    if (head === "key" && n === 2 && method === "POST") {
      if (!KEYS.has(parts[1])) return [400, { error: "unknown key" }];
      await this.call("key", { name: parts[1] });
      return [200, { sent: parts[1] }];
    }
    if (head === "seek" && n === 1 && method === "POST") {
      const args = seekArgs(body);
      if (!args) return [400, { error: 'send {"to": seconds} or {"by": seconds}' }];
      return [200, { to: (await this.call("seek", args)).to }];
    }
    if (head === "pause" && n === 1 && method === "POST") {
      const on = isObject(body) ? body.on : undefined;
      if (on !== undefined && on !== null && typeof on !== "boolean") return [400, { error: "on must be true or false" }];
      return [200, { paused: (await this.call("pause", typeof on === "boolean" ? { on } : {})).paused }];
    }
    if (head === "compare" && n === 2 && parts[1] === "hold" && method === "POST")
      return [200, { compare: (await this.call("compare_hold", {})).compare }];
    if (head === "projector" && method === "POST") {
      const b = isObject(body) ? body : {};
      const mem = b.memory ?? 0;
      if (typeof mem !== "number" || !Number.isInteger(mem) || mem < 0 || mem > 10) {
        return [400, { error: "memory must be 0 to 10" }];
      }
      const pm = b.picture_mode ?? "";
      if (typeof pm !== "string" || pm.length > 8) return [400, { error: "picture_mode must be a short code" }];
      const r: Record<string, unknown> = await this.call("projector", { memory: mem, picture_mode: pm });
      delete r.ok;
      return [200, r];
    }
    if (head === "debug" && n === 2 && method === "POST" && DEBUG_CMDS.has(parts[1])) {
      const r: Record<string, unknown> = await this.call(parts[1], isObject(body) ? body : {});
      delete r.ok;
      return [200, r];
    }
    return [404, { error: "not found" }];
  }
}

// ---- HTTP ------------------------------------------------------------------------

class TooLarge extends Error {}

function readBody(req: IncomingMessage, limit: number): Promise<Buffer> {
  return new Promise((resolve, reject) => {
    const declared = Number(req.headers["content-length"] ?? 0);
    if (declared > limit) {
      req.resume();
      return reject(new TooLarge());
    }
    const chunks: Buffer[] = [];
    let size = 0;
    req.on("data", (c: Buffer) => {
      size += c.length;
      if (size > limit) {
        req.removeAllListeners("data");
        req.resume();
        reject(new TooLarge());
      } else {
        chunks.push(c);
      }
    });
    req.on("end", () => resolve(Buffer.concat(chunks)));
    req.on("error", reject);
  });
}

function send(res: ServerResponse, code: number, payload: Json | Buffer, ctype = "application/json",
  headers: [string, string][] = []) {
  const data = Buffer.isBuffer(payload) ? payload : Buffer.from(JSON.stringify(payload));
  for (const [k, v] of headers) res.setHeader(k, v);
  res.setHeader("Content-Type", ctype);
  res.setHeader("Content-Length", data.length);
  res.setHeader("Cache-Control", "no-store");
  res.writeHead(code);
  res.end(data);
}

const BLOCKED: Json = { error: "too many wrong passwords: wait a minute" };
const SIGN_IN: Json = { error: "sign in needed", auth: true };

export interface Options {
  api: Api;
  webDir: string;
}

export function makeServer({ api, webDir }: Options): Server {
  const webRoot = (() => {
    try {
      return realpathSync(webDir);
    } catch {
      return webDir;
    }
  })();

  async function auth(req: IncomingMessage, res: ServerResponse, method: string, path: string, raw: unknown) {
    const a = api.auth;
    const addr = req.socket.remoteAddress ?? "";
    const headers = req.headers as Headers;
    const body = isObject(raw) ? raw : {};
    const secure = req.headers["x-forwarded-proto"] === "https";
    if (path === "/api/auth" && method === "GET") {
      return send(res, 200, { required: a.required, signed_in: await a.requestOk(headers, addr) });
    }
    if (path === "/api/auth/login" && method === "POST") {
      if (a.blocked(addr)) return send(res, 429, BLOCKED);
      if (!(await a.attempt(addr, body.password))) return send(res, 401, { error: "wrong password" });
      const hdr: [string, string][] = a.required ? [["Set-Cookie", a.cookie(a.newSession(), secure)]] : [];
      return send(res, 200, { signed_in: true }, undefined, hdr);
    }
    if (path === "/api/auth/logout" && method === "POST") {
      logs.get("auth").debug(`browser at ${addr} signed out`);
      return send(res, 200, { signed_in: false }, undefined, [["Set-Cookie", Auth.clearCookie()]]);
    }
    if (path === "/api/auth/password" && method === "POST") {
      if (a.required) {
        if (!(await a.requestOk(headers, addr))) return send(res, 401, SIGN_IN);
        if (a.blocked(addr)) return send(res, 429, BLOCKED);
        if (!(await a.attempt(addr, body.current))) return send(res, 401, { error: "the current password is wrong" });
      }
      const pw = body.new || "";
      if (typeof pw !== "string") return send(res, 400, { error: "the new password must be text" });
      try {
        await a.setPassword(pw);
      } catch (e) {
        if (e instanceof RangeError) return send(res, 400, { error: e.message });
        throw e;
      }
      // This browser stays signed in; every other session ends.
      const cookie = a.required ? a.cookie(a.newSession(), secure) : Auth.clearCookie();
      return send(res, 200, { required: a.required, signed_in: true }, undefined, [["Set-Cookie", cookie]]);
    }
    return send(res, 404, { error: "not found" });
  }

  async function apiRequest(req: IncomingMessage, res: ServerResponse, method: string, url: URL) {
    const path = url.pathname;
    const rawUpload = method === "POST" && path.startsWith("/api/luts/");
    let body: unknown = null;
    let data: Buffer;
    try {
      data = await readBody(req, rawUpload ? LUT_LIMIT : JSON_LIMIT);
    } catch (e) {
      if (e instanceof TooLarge) return send(res, 413, { error: "request too large" }, undefined, [["Connection", "close"]]);
      throw e;
    }
    if (data.length) {
      if (rawUpload) {
        body = data;
      } else {
        try {
          body = JSON.parse(data.toString("utf8"));
        } catch {
          return send(res, 400, { error: "invalid JSON" });
        }
      }
    }
    if (path === "/api/auth" || path.startsWith("/api/auth/")) return auth(req, res, method, path, body);
    const addr = req.socket.remoteAddress ?? "";
    if (!(await api.auth.requestOk(req.headers as Headers, addr))) {
      return api.auth.blocked(addr) ? send(res, 429, BLOCKED) : send(res, 401, SIGN_IN);
    }
    if (method === "GET" && path === "/api/logs/download") {
      const d = new Date();
      const name = `kestrel-logs-${d.getFullYear()}${p2(d.getMonth() + 1)}${p2(d.getDate())}-` +
        `${p2(d.getHours())}${p2(d.getMinutes())}.txt`;
      return send(res, 200, Buffer.from(await api.logsText()), "text/plain; charset=utf-8",
        [["Content-Disposition", `attachment; filename="${name}"`]]);
    }
    let code: number, out: Json;
    try {
      if (method === "POST" && path === "/api/compare/capture") {
        const { name, png } = await api.captureCompare();
        return send(res, 200, png, "image/png", [["Content-Disposition", `attachment; filename="${name}"`]]);
      }
      [code, out] = await api.handle(method, path, body, url.searchParams);
    } catch (e) {
      if (e instanceof EngineError) {
        [code, out] = [503, { error: e.message }];
      } else if (e instanceof EngineRefused || e instanceof URIError || e instanceof RangeError) {
        [code, out] = [400, { error: e.message }];
      } else {
        // A bug: answer, and leave a trace in the log.
        const err = e as Error;
        log.error(`${method} ${path} failed: ${err.stack ?? err}`);
        [code, out] = [500, { error: `internal error (${err.name ?? "Error"}); details in the log` }];
      }
    }
    send(res, code, out);
  }

  function staticFile(res: ServerResponse, pathname: string) {
    const rel = pathname === "/" ? "index.html" : pathname.replace(/^\/+/, "");
    let full: string;
    try {
      full = realpathSync(join(webRoot, rel));
      if (!full.startsWith(webRoot + sep) || !statSync(full).isFile()) throw new Error();
    } catch {
      return send(res, 404, { error: "not found" });
    }
    send(res, 200, readFileSync(full), MIME[extname(full).toLowerCase()] ?? "application/octet-stream");
  }

  const server = createServer(async (req, res) => {
    res.setHeader("Server", "kestrel-ui");
    const method = req.method ?? "GET";
    const target = req.url ?? "/";
    let url = new URL("http://x/");
    try {
      url = new URL(target.startsWith("/") ? target : "/" + target, "http://x");
      if (url.host !== "x") throw new URIError("bad path"); // "//host/...": not a path on this box
    } catch {
      return send(res, 400, { error: "bad request" });
    }
    try {
      if (target.startsWith("/api/")) {
        if (method === "GET" || method === "POST" || method === "DELETE") return await apiRequest(req, res, method, url);
        return send(res, 501, { error: "unsupported method" });
      }
      if (method === "GET") return staticFile(res, url.pathname);
      send(res, 405, { error: "method not allowed" });
    } catch (e) {
      log.error(`${method} ${url.pathname} failed: ${(e as Error).stack ?? e}`);
      if (!res.headersSent) send(res, 500, { error: "internal error; details in the log" });
      else res.destroy();
    }
  });
  return server;
}
