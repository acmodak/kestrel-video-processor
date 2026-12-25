// SPDX-License-Identifier: GPL-3.0-or-later
// Test helpers: a fake kestreld on a temporary Unix socket, and either web
// server (Node or Python) started against it as a child process.

import { spawn, spawnSync, type ChildProcess } from "node:child_process";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { createServer as netServer, type Server as NetServer, type Socket } from "node:net";
import { tmpdir } from "node:os";
import { join } from "node:path";

export const REPO = new URL("../../", import.meta.url).pathname;

type Req = Record<string, unknown> & { cmd: string };
const clone = <T>(v: T): T => JSON.parse(JSON.stringify(v));

/** Speaks kestreld's control protocol with a tiny in-memory state. */
export class FakeEngine {
  settings: Record<string, Record<string, unknown>> = {
    tonemap: { brightness: 0.0, curve: "spline" }, input: { source: "file" },
  };
  saved = clone(this.settings);
  calls: Req[] = [];
  private capture = "";
  captureError = "";
  readonly path: string;
  private srv: NetServer;
  private clients = new Set<Socket>();

  constructor(path: string) {
    this.path = path;
    this.srv = netServer((c) => {
      this.clients.add(c);
      c.on("close", () => this.clients.delete(c));
      c.on("error", () => undefined);
      let buf = "";
      c.setEncoding("utf8");
      c.on("data", (d: string) => {
        buf += d;
        let i: number;
        while ((i = buf.indexOf("\n")) >= 0) {
          const req = JSON.parse(buf.slice(0, i)) as Req;
          buf = buf.slice(i + 1);
          this.calls.push(req);
          c.write(JSON.stringify(this.reply(req)) + "\n");
        }
      });
    });
  }

  start(): Promise<void> {
    return new Promise((resolve) => this.srv.listen(this.path, resolve));
  }

  stop(): Promise<void> {
    for (const c of this.clients) c.destroy();
    return new Promise((resolve) => this.srv.close(() => resolve()));
  }

  /** The newest call of one command (the Python server also polls in the background). */
  last(cmd: string): Req | undefined {
    for (let i = this.calls.length - 1; i >= 0; i--) if (this.calls[i].cmd === cmd) return this.calls[i];
    return undefined;
  }

  reply(req: Req): Record<string, unknown> {
    switch (req.cmd) {
      case "status":
        return { ok: true, status: { counters: { presented: 1 }, signal: "none" } };
      case "get_settings":
        return { ok: true, settings: this.settings, unsaved: JSON.stringify(this.settings) !== JSON.stringify(this.saved) };
      case "get_saved":
        return { ok: true, settings: this.saved };
      case "inputs":
        return { ok: true, inputs: { kinds: ["v4l2"], ports: [{ id: "v4l2:/dev/video0", kind: "v4l2", device: "/dev/video0",
          hw_name: "rk_hdmirx", name: "Apple TV", signal: "locked", format: "3840x2160 23.976", active: true }] } };
      case "schema":
        return { ok: true, schema: { tonemap: { brightness: { min: -1, max: 1 } } } };
      case "revert":
        this.settings = clone(this.saved);
        return { ok: true, settings: this.settings, unsaved: false };
      case "set_settings": {
        const patch = req.patch as Record<string, Record<string, unknown>>;
        if ("bad" in patch) return { ok: false, error: "no such setting: bad" };
        for (const [k, v] of Object.entries(patch)) this.settings[k] = { ...(this.settings[k] ?? {}), ...v };
        return { ok: true, settings: this.settings };
      }
      case "save":
        this.saved = clone(this.settings);
        return { ok: true };
      case "scopes":
        return {
          ok: true, curve: { in_nits: [1], out_nits: [1] },
          preview: Number(req.preview_width) === 128
            ? { width: 1, height: 2, rgb_b64: Buffer.from([1, 2, 3, 4, 5, 6]).toString("base64") }
            : { width: 2, height: 1, rgb: [255, 0, 0, 0, 255, 0] },
        };
      case "key":
        return { ok: true };
      case "seek":
        return { ok: true, to: req.to ?? 100 + Number(req.by ?? 0) };
      case "pause":
        return { ok: true, paused: req.on ?? true };
      case "compare_hold":
        return { ok: true, compare: { mode: "held", split: 0.5, line: true } };
      case "compare_capture":
        if (this.captureError) return { ok: false, error: this.captureError };
        this.capture = String(req.path);
        writeFileSync(this.capture, "PNG!");
        return { ok: true, state: "waiting" };
      case "compare_capture_status":
        return { ok: true, state: "done", path: this.capture, error: "", mode: "original", hdr: true };
      case "projector":
        return { ok: true, memory: req.memory ?? 0, picture_mode: req.picture_mode ?? "", error: "" };
      case "log": {
        const lines = [
          { seq: 1, time: 1765100000.0, level: "info", module: "engine", message: "started" },
          { seq: 2, time: 1765100001.0, level: "warn", module: "flow", message: "flow late" },
        ];
        return { ok: true, lines: lines.filter((x) => x.seq > Number(req.after ?? 0)), last: 2, level: "info" };
      }
      case "bypass": case "trace": case "tap": case "freeze": case "step":
        return { ok: true, echo: req };
      default:
        return { ok: false, error: "unknown command" };
    }
  }
}

export function freePort(): Promise<number> {
  return new Promise((resolve, reject) => {
    const s = netServer();
    s.once("error", reject);
    s.listen(0, "127.0.0.1", () => {
      const a = s.address();
      const port = typeof a === "object" && a ? a.port : 0;
      s.close(() => resolve(port));
    });
  });
}

export type Kind = "node" | "python";

/** Which servers to test: KESTREL_SERVERS=node,python (default: both, Python when python3 is there). */
export function kinds(): Kind[] {
  const env = process.env.KESTREL_SERVERS;
  if (env) return env.split(",").map((s) => s.trim()).filter((s): s is Kind => s === "node" || s === "python");
  const py = spawnSync("python3", ["--version"]).status === 0;
  return py ? ["node", "python"] : ["node"];
}

export interface Running {
  base: string;
  stop(): Promise<void>;
  output(): string;
}

/** Start one server against `socket`, with its state in `dir`; resolves once it answers. */
export async function startServer(kind: Kind, socket: string, dir: string): Promise<Running> {
  const port = await freePort();
  const common = ["--socket", socket, "--bind", "127.0.0.1", "--port", String(port),
    "--profiles", join(dir, "profiles"), "--luts", join(dir, "luts"), "--state", join(dir, "state")];
  const child: ChildProcess = kind === "node"
    ? spawn(process.execPath, [join(REPO, "server/src/main.ts"), ...common], { stdio: ["ignore", "pipe", "pipe"] })
    : spawn("python3", ["-m", "kestrel_ui", ...common], {
      cwd: join(REPO, "ui"), stdio: ["ignore", "pipe", "pipe"], env: { ...process.env, PYTHONDONTWRITEBYTECODE: "1" },
    });
  let out = "";
  child.stdout!.on("data", (d) => (out += d));
  child.stderr!.on("data", (d) => (out += d));
  const base = `http://127.0.0.1:${port}`;
  const deadline = Date.now() + 10000;
  for (;;) {
    if (child.exitCode !== null) throw new Error(`${kind} server exited: ${out}`);
    try {
      await fetch(base + "/api/auth");
      break;
    } catch {
      if (Date.now() > deadline) {
        child.kill();
        throw new Error(`${kind} server did not start: ${out}`);
      }
      await new Promise((r) => setTimeout(r, 50));
    }
  }
  return {
    base,
    output: () => out,
    stop: () => new Promise((resolve) => {
      if (child.exitCode !== null) return resolve();
      child.once("exit", () => resolve());
      child.kill("SIGTERM");
      setTimeout(() => child.kill("SIGKILL"), 2000).unref();
    }),
  };
}

/** A temporary directory with a fake engine in it. */
export async function setup(): Promise<{ dir: string; engine: FakeEngine; cleanup(): Promise<void> }> {
  const dir = mkdtempSync(join(tmpdir(), "kestrel-test-"));
  const engine = new FakeEngine(join(dir, "k.sock"));
  await engine.start();
  return {
    dir, engine,
    cleanup: async () => {
      await engine.stop().catch(() => undefined);
      rmSync(dir, { recursive: true, force: true });
    },
  };
}

export interface Answer {
  status: number;
  body: any;
  headers: Headers;
}

/** One request; JSON in and (when it is JSON) out. */
export async function req(base: string, path: string, opts: {
  method?: string; body?: unknown; raw?: string | Buffer; headers?: Record<string, string>;
} = {}): Promise<Answer> {
  const headers: Record<string, string> = { ...(opts.headers ?? {}) };
  let body: string | Buffer | undefined;
  if (opts.raw !== undefined) body = opts.raw;
  else if (opts.body !== undefined) {
    body = JSON.stringify(opts.body);
    headers["Content-Type"] = "application/json";
  }
  const r = await fetch(base + path, { method: opts.method ?? (body !== undefined ? "POST" : "GET"), headers, body });
  const text = await r.text();
  let parsed: unknown = text;
  if ((r.headers.get("content-type") ?? "").startsWith("application/json")) parsed = JSON.parse(text);
  return { status: r.status, body: parsed, headers: r.headers };
}

/** The session cookie a response set ("" when none). */
export function sessionCookie(a: Answer): string {
  const c = a.headers.getSetCookie().find((s) => s.startsWith("kestrel_session="));
  return c ? c.split(";")[0] : "";
}
