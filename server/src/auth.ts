// SPDX-License-Identifier: GPL-3.0-or-later
// Optional password for the web UI, the REST API and the automation server.
// Same file, hash and cookies as the Python kestrel-ui (auth.py), so either
// server can run on a box without anyone setting the password again or
// signing in again.
//
// No password is set at first, and then everything is open. Once one is set:
//   - the web page asks for it and keeps the browser signed in for 30 days
//     (a signed, HttpOnly, SameSite=Strict cookie);
//   - scripts send it with HTTP Basic authentication (any user name):
//     curl -u :PASSWORD http://box:8080/api/status
// Only a scrypt hash is kept, in /var/lib/kestrel/auth.json (mode 600), with a
// random key that signs sessions. Changing or removing the password makes a new
// key, which signs everyone else out. After 5 wrong passwords within a minute
// from one address, that address must wait a minute.

import { createHmac, randomBytes, scrypt, timingSafeEqual } from "node:crypto";
import { mkdirSync, readFileSync, renameSync, statSync, unlinkSync, writeFileSync } from "node:fs";
import { dirname } from "node:path";
import { get } from "./logs.ts";

const log = get("auth");

export const SESSION_DAYS = 30;
export const COOKIE = "kestrel_session";
export const MAX_FAILS = 5;
export const FAIL_WINDOW_S = 60;
export const MIN_LENGTH = 6;
const SCRYPT = { N: 2 ** 14, r: 8, p: 1 };
const KEY_LEN = 32;

interface AuthData {
  hash: string; // hex
  salt: string; // hex
  secret: string; // hex: signs session cookies
}

export type Headers = Record<string, string | string[] | undefined>;

function header(h: Headers, name: string): string {
  const v = h[name.toLowerCase()];
  return Array.isArray(v) ? v.join(", ") : v ?? "";
}

function hash(password: string, salt: Buffer): Promise<Buffer> {
  return new Promise((resolve, reject) =>
    scrypt(password, salt, KEY_LEN, SCRYPT, (err, key) => (err ? reject(err) : resolve(key))));
}

function sameText(a: string, b: string): boolean {
  const x = Buffer.from(a), y = Buffer.from(b);
  return x.length === y.length && timingSafeEqual(x, y);
}

export class Auth {
  readonly path: string;
  private clock: () => number; // seconds
  private fails = new Map<string, number[]>();
  private mtime: bigint | null = null;
  private cached: AuthData | null;

  constructor(path: string, clock: () => number = () => Date.now() / 1000) {
    this.path = path;
    this.clock = clock;
    this.cached = this.load();
  }

  private stamp(): bigint | null {
    try {
      return statSync(this.path, { bigint: true }).mtimeNs;
    } catch {
      return null;
    }
  }

  private load(): AuthData | null {
    this.mtime = this.stamp();
    try {
      const d = JSON.parse(readFileSync(this.path, "utf8"));
      if (d && ["hash", "salt", "secret"].every((k) => typeof d[k] === "string")) return d as AuthData;
    } catch {
      // no file, or not ours: no password
    }
    return null;
  }

  /** The current password data; picks up a password set or cleared from the command line. */
  get data(): AuthData | null {
    if (this.stamp() !== this.mtime) this.cached = this.load();
    return this.cached;
  }

  get required(): boolean {
    return this.data !== null;
  }

  // ---- password ----------------------------------------------------------------

  async check(password: unknown): Promise<boolean> {
    const d = this.data;
    if (d === null) return true;
    if (typeof password !== "string") return false;
    const h = await hash(password, Buffer.from(d.salt, "hex"));
    return sameText(h.toString("hex"), d.hash);
  }

  /** Set a new password ("" removes it). Everyone is signed out. Throws on a short one. */
  async setPassword(password: string): Promise<void> {
    if (!password) {
      try {
        unlinkSync(this.path);
      } catch (e) {
        if ((e as NodeJS.ErrnoException).code !== "ENOENT") throw e;
      }
      this.cached = null;
      this.mtime = null;
      log.info("password removed: the web UI and the automation server are open");
      return;
    }
    if ([...password].length < MIN_LENGTH) throw new RangeError(`use at least ${MIN_LENGTH} characters`);
    const salt = randomBytes(16);
    const d: AuthData = {
      hash: (await hash(password, salt)).toString("hex"),
      salt: salt.toString("hex"),
      secret: randomBytes(32).toString("hex"),
    };
    mkdirSync(dirname(this.path) || ".", { recursive: true });
    const tmp = this.path + ".tmp";
    try {
      unlinkSync(tmp);
    } catch {
      // not there
    }
    writeFileSync(tmp, JSON.stringify(d), { mode: 0o600 });
    renameSync(tmp, this.path);
    this.cached = d;
    this.mtime = this.stamp();
    log.info("password set: every other browser and connection is signed out");
  }

  // ---- sessions ----------------------------------------------------------------

  private sign(msg: string): string {
    return createHmac("sha256", Buffer.from(this.data!.secret, "hex")).update(msg).digest("hex");
  }

  newSession(): string {
    const expiry = Math.floor(this.clock()) + SESSION_DAYS * 86400;
    const msg = `${expiry}.${randomBytes(8).toString("hex")}`;
    return `${msg}.${this.sign(msg)}`;
  }

  sessionOk(token: string): boolean {
    if (this.data === null) return true;
    const parts = token.split(".");
    if (parts.length !== 3 || !/^-?\d+$/.test(parts[0])) return false;
    const [expiry, nonce, sig] = parts;
    if (Number(expiry) < this.clock()) return false;
    return sameText(this.sign(`${expiry}.${nonce}`), sig);
  }

  cookie(token: string, secure = false): string {
    return `${COOKIE}=${token}; Path=/; HttpOnly; SameSite=Strict; Max-Age=${SESSION_DAYS * 86400}` +
      (secure ? "; Secure" : "");
  }

  static clearCookie(): string {
    return `${COOKIE}=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0`;
  }

  // ---- requests ----------------------------------------------------------------

  /** A request carries a valid session cookie or HTTP Basic password
   * (Basic attempts count towards the slow-down like sign-ins). */
  async requestOk(headers: Headers, addr = ""): Promise<boolean> {
    if (this.data === null) return true;
    for (const part of header(headers, "cookie").split(";")) {
      const p = part.trim();
      const i = p.indexOf("=");
      const [k, v] = i < 0 ? [p, ""] : [p.slice(0, i), p.slice(i + 1)];
      if (k === COOKIE && this.sessionOk(v)) return true;
    }
    const h = header(headers, "authorization");
    if (h.startsWith("Basic ")) {
      const text = Buffer.from(h.slice(6), "base64").toString("utf8");
      const i = text.indexOf(":");
      return this.attempt(addr, i < 0 ? "" : text.slice(i + 1));
    }
    return false;
  }

  /** True while an address has too many recent failures. */
  blocked(addr: string): boolean {
    const now = this.clock();
    const f = (this.fails.get(addr) ?? []).filter((t) => now - t < FAIL_WINDOW_S);
    if (f.length) this.fails.set(addr, f);
    else this.fails.delete(addr);
    return f.length >= MAX_FAILS;
  }

  /** Check a password from addr, counting failures. True if right. */
  async attempt(addr: string, password: unknown): Promise<boolean> {
    if (this.blocked(addr)) return false;
    const ok = await this.check(password);
    if (!ok) {
      const f = this.fails.get(addr) ?? [];
      f.push(this.clock());
      this.fails.set(addr, f);
      if (this.blocked(addr)) {
        log.warn(`${addr || "?"}: ${MAX_FAILS} wrong passwords within ${FAIL_WINDOW_S} s; refused for a minute`);
      } else {
        log.warn(`wrong password from ${addr || "?"}`);
      }
    } else {
      this.fails.delete(addr);
    }
    return ok;
  }
}
