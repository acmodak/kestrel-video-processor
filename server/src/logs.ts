// SPDX-License-Identifier: GPL-3.0-or-later
// Logging for the Node server, in the same form as kestreld's and the Python
// kestrel-ui's: one line per message on stderr. Under systemd (stderr is the
// journal stream named in JOURNAL_STREAM) each line starts with the journal's
// priority marker, so `journalctl -u kestrel-ui -p warning` shows only
// problems; elsewhere it starts with the local time. The last lines are kept in
// memory for the web UI's Logs page (GET /api/logs).

import { fstatSync } from "node:fs";

export type Level = "debug" | "info" | "warn" | "error";
export interface LogLine {
  seq: number;
  time: number; // Unix seconds
  level: Level;
  module: string;
  message: string;
}

export const LEVELS: readonly Level[] = ["debug", "info", "warn", "error"];
const RANK: Record<Level, number> = { debug: 0, info: 1, warn: 2, error: 3 };
const PRIO: Record<Level, number> = { debug: 7, info: 6, warn: 4, error: 3 };
const RING_SIZE = 2000;

export function journalAttached(fd = 2, env: NodeJS.ProcessEnv = process.env): boolean {
  const m = /^(\d+):(\d+)$/.exec(env.JOURNAL_STREAM ?? "");
  if (!m) return false;
  try {
    const st = fstatSync(fd, { bigint: true });
    return st.dev === BigInt(m[1]) && st.ino === BigInt(m[2]);
  } catch {
    return false;
  }
}

const pad = (n: number, w = 2) => String(n).padStart(w, "0");

export function formatLine(level: Level, module: string, message: string, when: number, journal: boolean): string {
  let head: string;
  if (journal) {
    head = `<${PRIO[level]}>`;
  } else {
    const d = new Date(when * 1000);
    head = `${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}.${pad(d.getMilliseconds(), 3)} `;
  }
  return `${head}${level.padEnd(5)} ${module.padEnd(9)} ${message}`;
}

/** One message, one line: newlines (e.g. in a stack trace) folded with " | ". */
function oneLine(message: string): string {
  return message.split(/\r?\n/).map((s) => s.trim()).filter(Boolean).join(" | ");
}

class Ring {
  lines: LogLine[] = [];
  seq = 0;

  add(level: Level, module: string, message: string, time: number) {
    this.seq += 1;
    this.lines.push({ seq: this.seq, time, level, module, message });
    if (this.lines.length > RING_SIZE) this.lines.shift();
  }

  recent(after = 0, limit = 500): [LogLine[], number] {
    const out = this.lines.filter((e) => e.seq > after);
    return [out.slice(-limit), this.seq];
  }
}

export const ring = new Ring();
let minLevel: Level = "info";
let printing = false;
let journal = false;

/** Start printing lines on stderr (without this, lines only go to the ring). */
export function setup(level: Level = "info", useJournal?: boolean) {
  minLevel = level;
  printing = true;
  journal = useJournal ?? journalAttached();
}

export function setLevel(level: Level) {
  minLevel = level;
}

export class Logger {
  readonly module: string;
  constructor(module: string) {
    this.module = module;
  }

  log(level: Level, message: string) {
    if (RANK[level] < RANK[minLevel]) return;
    const when = Date.now() / 1000;
    const msg = oneLine(message);
    ring.add(level, this.module, msg, when);
    if (printing) process.stderr.write(formatLine(level, this.module, msg, when, journal) + "\n");
  }
  debug(m: string) { this.log("debug", m); }
  info(m: string) { this.log("info", m); }
  warn(m: string) { this.log("warn", m); }
  error(m: string) { this.log("error", m); }
}

export function get(module: string): Logger {
  return new Logger(module);
}
