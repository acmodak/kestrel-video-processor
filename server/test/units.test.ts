// SPDX-License-Identifier: GPL-3.0-or-later
// Unit tests: PNG encoder, log lines, engine client.

import assert from "node:assert/strict";
import { test } from "node:test";
import { crc32, inflateSync } from "node:zlib";
import { EngineClient, EngineError } from "../src/engine.ts";
import { formatLine } from "../src/logs.ts";
import { encodeRgb } from "../src/png.ts";
import { setup } from "./helpers.ts";

test("png: signature, header, pixels and checksums", () => {
  const png = encodeRgb(2, 1, Uint8Array.from([255, 0, 0, 0, 255, 0]));
  assert.deepEqual([...png.subarray(0, 8)], [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  const chunks: Record<string, Buffer> = {};
  for (let i = 8; i < png.length;) {
    const len = png.readUInt32BE(i);
    const tag = png.toString("latin1", i + 4, i + 8);
    const data = png.subarray(i + 8, i + 8 + len);
    assert.equal(png.readUInt32BE(i + 8 + len), crc32(png.subarray(i + 4, i + 8 + len)) >>> 0, `${tag} crc`);
    chunks[tag] = data;
    i += 12 + len;
  }
  assert.deepEqual(Object.keys(chunks), ["IHDR", "IDAT", "IEND"]);
  assert.equal(chunks.IHDR.readUInt32BE(0), 2);
  assert.equal(chunks.IHDR.readUInt32BE(4), 1);
  assert.deepEqual([...inflateSync(chunks.IDAT)], [0, 255, 0, 0, 0, 255, 0]);
  assert.throws(() => encodeRgb(2, 2, new Uint8Array(3)), RangeError);
});

test("log lines: same shape as the engine's and the Python server's", () => {
  assert.equal(formatLine("warn", "auth", "wrong password", 0, true), "<4>warn  auth      wrong password");
  assert.equal(formatLine("error", "server", "x", 0, true), "<3>error server    x");
  assert.match(formatLine("info", "server", "up", 1765100000.25, false), /^\d\d:\d\d:\d\d\.250 info  server    up$/);
});

test("engine client: calls queued on one connection, reconnects, reports a stopped engine", async () => {
  const env = await setup();
  try {
    const c = new EngineClient(env.engine.path);
    const replies = await Promise.all([c.call("status"), c.call("get_settings"), c.call("nope")]);
    assert.deepEqual(replies.map((r) => r.ok), [true, true, false]);
    assert.deepEqual(env.engine.calls.map((r) => r.cmd), ["status", "get_settings", "nope"]);
    await env.engine.stop(); // drops the connection
    await env.engine.start();
    assert.equal((await c.call("status")).ok, true); // reconnected
    await env.engine.stop();
    await assert.rejects(c.call("status"), EngineError);
    c.close();
  } finally {
    await env.cleanup();
  }
});
