// SPDX-License-Identifier: GPL-3.0-or-later
// Client for kestreld's control socket: newline-delimited JSON over a Unix
// socket, one request at a time per connection (calls are queued), reconnecting
// once when the connection has gone.

import { connect, type Socket } from "node:net";

export class EngineError extends Error {}

export type Reply = Record<string, unknown> & { ok?: boolean; error?: string };

export class EngineClient {
  readonly path: string;
  readonly timeoutMs: number;
  private sock: Socket | null = null;
  private buf = "";
  private queue: Promise<unknown> = Promise.resolve();

  constructor(path: string, timeoutMs = 2000) {
    this.path = path;
    this.timeoutMs = timeoutMs;
  }

  /** Send one command; resolves with the engine's reply. */
  call(cmd: string, args: Record<string, unknown> = {}): Promise<Reply> {
    const run = async (): Promise<Reply> => {
      const line = JSON.stringify({ ...args, cmd }) + "\n";
      for (const attempt of [0, 1]) {
        try {
          return await this.exchange(line);
        } catch (e) {
          this.close();
          if (attempt === 1) throw new EngineError(`engine not reachable at ${this.path}: ${(e as Error).message}`);
        }
      }
      throw new EngineError("unreachable");
    };
    const p = this.queue.then(run, run);
    this.queue = p.catch(() => undefined);
    return p;
  }

  close() {
    this.sock?.destroy();
    this.sock = null;
    this.buf = "";
  }

  private open(): Promise<Socket> {
    if (this.sock) return Promise.resolve(this.sock);
    return new Promise((resolve, reject) => {
      const s = connect(this.path);
      s.setEncoding("utf8");
      const fail = (e: Error) => reject(e);
      s.once("error", fail);
      s.once("connect", () => {
        s.off("error", fail);
        s.on("error", () => { if (this.sock === s) this.close(); });
        s.on("close", () => { if (this.sock === s) this.sock = null; });
        this.sock = s;
        this.buf = "";
        resolve(s);
      });
    });
  }

  private async exchange(line: string): Promise<Reply> {
    const s = await this.open();
    return new Promise((resolve, reject) => {
      const done = (err: Error | null, reply?: Reply) => {
        clearTimeout(timer);
        s.off("data", onData);
        s.off("close", onClose);
        s.off("error", onError);
        if (err) reject(err);
        else resolve(reply!);
      };
      // The buffer is empty here: a failed or timed-out call closes the
      // connection, so a late reply can never be taken for the next one.
      const onData = (chunk: string) => {
        this.buf += chunk;
        const i = this.buf.indexOf("\n");
        if (i < 0) return;
        const text = this.buf.slice(0, i);
        this.buf = this.buf.slice(i + 1);
        try {
          done(null, JSON.parse(text) as Reply);
        } catch (e) {
          done(e as Error);
        }
      };
      const onClose = () => done(new Error("engine closed the connection"));
      const onError = (e: Error) => done(e);
      const timer = setTimeout(() => done(new Error("timed out")), this.timeoutMs);
      s.on("data", onData);
      s.once("close", onClose);
      s.once("error", onError);
      s.write(line);
    });
  }
}
