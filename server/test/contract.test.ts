// SPDX-License-Identifier: GPL-3.0-or-later
// The REST API's contract: the same tests run against the Node server and the
// Python kestrel-ui (KESTREL_SERVERS=node,python; default both when python3 is
// there). Covers what the Node server has ported so far; see server.ts.

import { existsSync } from "node:fs";
import assert from "node:assert/strict";
import { after, before, describe, test } from "node:test";
import { kinds, req, sessionCookie, setup, startServer, type FakeEngine, type Running } from "./helpers.ts";

const BASIC = (pw: string) => ({ Authorization: "Basic " + Buffer.from(":" + pw).toString("base64") });

for (const kind of kinds()) {
  describe(`${kind} server: API`, () => {
    let env: Awaited<ReturnType<typeof setup>>;
    let srv: Running;
    let engine: FakeEngine;
    let base: string;

    before(async () => {
      env = await setup();
      engine = env.engine;
      srv = await startServer(kind, engine.path, env.dir);
      base = srv.base;
    });
    after(async () => {
      await srv?.stop();
      await env?.cleanup();
    });

    test("status comes from the engine", async () => {
      const r = await req(base, "/api/status");
      assert.equal(r.status, 200);
      assert.equal(r.body.counters.presented, 1);
    });

    test("settings: read, patch, refuse", async () => {
      assert.equal((await req(base, "/api/settings")).body.tonemap.curve, "spline");
      const r = await req(base, "/api/settings", { body: { tonemap: { brightness: 0.5 } } });
      assert.equal(r.status, 200);
      assert.equal(r.body.tonemap.brightness, 0.5);
      assert.deepEqual(engine.last("set_settings")!.patch, { tonemap: { brightness: 0.5 } });
      assert.equal((await req(base, "/api/settings", { body: [1, 2] })).status, 400);
      assert.equal((await req(base, "/api/settings", { method: "POST", raw: "{nope" })).status, 400);
      const bad = await req(base, "/api/settings", { body: { bad: { x: 1 } } });
      assert.equal(bad.status, 400);
      assert.match(bad.body.error, /no such setting/);
    });

    test("capture inputs", async () => {
      const r = await req(base, "/api/inputs");
      assert.equal(r.status, 200);
      assert.deepEqual(r.body.kinds, ["v4l2"]);
      assert.equal(r.body.ports[0].name, "Apple TV");
      assert.equal(r.body.ports[0].signal, "locked");
    });

    test("schema", async () => {
      assert.equal((await req(base, "/api/schema")).body.tonemap.brightness.max, 1);
    });

    test("unsaved, revert and save", async () => {
      await req(base, "/api/settings", { body: { tonemap: { brightness: 0.7 } } });
      assert.equal((await req(base, "/api/layers")).body.unsaved, true);
      const r = await req(base, "/api/revert", { method: "POST" });
      assert.equal(r.status, 200);
      assert.equal(r.body.tonemap.brightness, 0.0);
      assert.equal((await req(base, "/api/layers")).body.unsaved, false);
      await req(base, "/api/settings", { body: { tonemap: { brightness: 0.2 } } });
      assert.deepEqual((await req(base, "/api/save", { method: "POST" })).body, { saved: true });
      const layers = (await req(base, "/api/layers")).body;
      assert.equal(layers.unsaved, false);
      assert.equal(layers.base, false);
      assert.deepEqual(layers.base_differs, []);
    });

    test("save for all inputs", async () => {
      assert.equal((await req(base, "/api/save", { body: { scope: "all" } })).status, 200);
      assert.deepEqual(engine.last("save"), { cmd: "save", scope: "all" });
      assert.equal((await req(base, "/api/save", { body: { scope: "some" } })).status, 400);
      await req(base, "/api/save", { method: "POST" });
      assert.deepEqual(engine.last("save"), { cmd: "save" });
    });

    test("scopes: choices forwarded, unknown ones replaced", async () => {
      await req(base, "/api/scopes?waveform=parade&scale=display&colour=1&analysis=96");
      let c = engine.last("scopes")!;
      assert.deepEqual([c.waveform, c.scale, c.colour, c.analysis_width], ["parade", "display", true, 96]);
      await req(base, "/api/scopes?waveform=evil&scale=x&analysis=-3");
      c = engine.last("scopes")!;
      assert.deepEqual([c.waveform, c.scale, c.colour, c.analysis_width], ["max", "source", false, 0]);
    });

    test("scopes: preview width clamped", async () => {
      for (const [asked, sent] of [["640", 640], ["10", 64], ["99999", 1280], ["abc", 320], ["", 320]] as const) {
        await req(base, `/api/scopes?preview=${asked}`);
        assert.equal(engine.last("scopes")!.preview_width, sent, `preview=${asked}`);
      }
    });

    test("scopes: the preview is an image (from rgb or rgb_b64)", async () => {
      for (const w of ["640", "128"]) {
        const r = await req(base, `/api/scopes?preview=${w}`);
        assert.equal(r.status, 200);
        assert.match(r.body.preview.src, /^data:image\/(png|jpeg);base64,/);
        assert.equal(r.body.ok, undefined);
        assert.deepEqual(r.body.curve, { in_nits: [1], out_nits: [1] });
      }
      const r = await req(base, "/api/scopes?preview=128");
      assert.deepEqual([r.body.preview.width, r.body.preview.height], [1, 2]);
    });

    test("remote keys are whitelisted", async () => {
      const r = await req(base, "/api/key/menu", { method: "POST" });
      assert.deepEqual([r.status, r.body], [200, { sent: "menu" }]);
      assert.deepEqual(engine.last("key"), { cmd: "key", name: "menu" });
      const o = await req(base, "/api/key/osd", { method: "POST" }); // Kestrel's menu over Kodi's
      assert.deepEqual([o.status, o.body], [200, { sent: "osd" }]);
      assert.equal((await req(base, "/api/key/reboot", { method: "POST" })).status, 400);
    });

    test("seek: to or by, numbers checked", async () => {
      let r = await req(base, "/api/seek", { body: { to: 754.5 } });
      assert.deepEqual([r.status, r.body], [200, { to: 754.5 }]);
      assert.deepEqual(engine.last("seek"), { cmd: "seek", to: 754.5 });
      r = await req(base, "/api/seek", { body: { by: -10 } });
      assert.deepEqual([r.status, r.body], [200, { to: 90 }]);
      assert.deepEqual(engine.last("seek"), { cmd: "seek", by: -10 });
      for (const bad of [{}, { to: 1, by: 1 }, { to: -1 }, { to: "60" }, { by: true }, { to: 1e9 }, { by: null }]) {
        assert.equal((await req(base, "/api/seek", { body: bad })).status, 400, JSON.stringify(bad));
      }
      assert.equal((await req(base, "/api/seek/60", { body: {} })).status, 404);
    });

    test("pause: set or toggle", async () => {
      let r = await req(base, "/api/pause", { body: { on: false } });
      assert.deepEqual([r.status, r.body], [200, { paused: false }]);
      assert.deepEqual(engine.last("pause"), { cmd: "pause", on: false });
      r = await req(base, "/api/pause", { body: {} });
      assert.equal(r.status, 200);
      assert.deepEqual(engine.last("pause"), { cmd: "pause" });
      assert.equal((await req(base, "/api/pause", { body: { on: "yes" } })).status, 400);
    });

    test("compare/hold: holds the current settings as side B", async () => {
      const r = await req(base, "/api/compare/hold", { body: {} });
      assert.deepEqual([r.status, r.body], [200, { compare: { mode: "held", split: 0.5, line: true } }]);
      assert.deepEqual(engine.last("compare_hold"), { cmd: "compare_hold" });
      assert.equal((await req(base, "/api/compare/hold")).status, 404);
      assert.equal((await req(base, "/api/compare", { body: {} })).status, 404);
    });

    test("projector: memory and picture mode validated and forwarded", async () => {
      let r = await req(base, "/api/projector", { body: { memory: 3 } });
      assert.equal(r.status, 200);
      assert.equal(engine.last("projector")!.memory, 3);
      assert.equal(r.body.ok, undefined);
      r = await req(base, "/api/projector", { body: { picture_mode: "0C" } });
      assert.equal(r.body.picture_mode, "0C");
      for (const bad of [{ memory: 42 }, { memory: "1" }, { memory: -1 }, { picture_mode: 12 },
        { picture_mode: "123456789" }]) {
        assert.equal((await req(base, "/api/projector", { body: bad })).status, 400, JSON.stringify(bad));
      }
    });

    test("debug commands are whitelisted", async () => {
      const r = await req(base, "/api/debug/bypass", { body: { interp: true } });
      assert.equal(r.status, 200);
      assert.equal(engine.last("bypass")!.interp, true);
      assert.equal((await req(base, "/api/debug/stop", { body: {} })).status, 404);
    });

    test("unknown API paths and methods", async () => {
      assert.equal((await req(base, "/api/nothing")).status, 404);
      assert.equal((await req(base, "/api/status", { method: "POST", body: {} })).status, 404);
      assert.equal((await req(base, "/api/")).status, 404);
      assert.equal((await req(base, "/index.html", { method: "POST", body: {} })).status, 405);
    });

    test("too large a request is refused", async () => {
      const r = await req(base, "/api/settings", { method: "POST", raw: "x".repeat((1 << 20) + 1) });
      assert.equal(r.status, 413);
    });

    test("logs: engine and UI lines, newer only", async () => {
      let r = await req(base, "/api/logs");
      assert.equal(r.status, 200);
      assert.deepEqual(r.body.engine.map((l: { message: string }) => l.message), ["started", "flow late"]);
      assert.equal(r.body.engine_last, 2);
      assert.equal(r.body.level, "info");
      assert.ok(Array.isArray(r.body.ui));
      assert.ok(r.body.ui_last >= 1); // at least "web UI on http://..."
      r = await req(base, `/api/logs?engine_after=1&ui_after=${r.body.ui_last}`);
      assert.deepEqual(r.body.engine.map((l: { seq: number }) => l.seq), [2]);
      assert.equal(engine.last("log")!.after, 1);
    });

    test("compare/capture: the picture as a file, not kept on the box", async () => {
      let r = await req(base, "/api/compare/capture", { body: {} });
      assert.equal(r.status, 200);
      assert.equal(r.headers.get("content-type"), "image/png");
      assert.match(r.headers.get("content-disposition")!,
        /^attachment; filename="kestrel-compare-original-hdr10-\d{8}-\d{6}\.png"$/);
      assert.equal(r.body, "PNG!");
      const file = String(engine.last("compare_capture")!.path);
      assert.match(file, /\/compare-[0-9a-f]{16}\.png$/);
      assert.equal(existsSync(file), false);
      engine.captureError = "turn Compare on first";
      r = await req(base, "/api/compare/capture", { body: {} });
      engine.captureError = "";
      assert.deepEqual([r.status, r.body], [400, { error: "turn Compare on first" }]);
      assert.equal((await req(base, "/api/compare/capture")).status, 404);
    });

    test("logs: download as text, without settings", async () => {
      const r = await req(base, "/api/logs/download");
      assert.equal(r.status, 200);
      assert.match(r.headers.get("content-type")!, /^text\/plain/);
      assert.match(r.headers.get("content-disposition")!, /^attachment; filename="kestrel-logs-\d{8}-\d{4}\.txt"$/);
      assert.match(r.body, /^Kestrel logs, /);
      assert.match(r.body, /"presented": 1/);
      assert.match(r.body, /engine warn {2}flow {6}flow late/);
      assert.doesNotMatch(r.body, /spline/);
    });

    test("web UI files", async () => {
      const r = await req(base, "/");
      assert.equal(r.status, 200);
      assert.match(r.headers.get("content-type")!, /^text\/html/);
      assert.match(r.body, /<div id="root">/);
      assert.equal(r.headers.get("cache-control"), "no-store");
      assert.equal((await req(base, "/missing.js")).status, 404);
      assert.equal((await req(base, "/fonts/../../server.py")).status, 404);
      assert.equal((await req(base, "/%2e%2e/server.py")).status, 404);
    });

    test("engine down: 503", async () => {
      await engine.stop();
      const r = await req(base, "/api/status");
      assert.equal(r.status, 503);
      assert.match(r.body.error, /engine not reachable/);
      // The log page still works, with the UI's own lines.
      const l = await req(base, "/api/logs");
      assert.equal(l.status, 200);
      assert.ok(l.body.engine_error);
    });
  });

  describe(`${kind} server: password`, () => {
    let env: Awaited<ReturnType<typeof setup>>;
    let srv: Running;
    let base: string;

    before(async () => {
      env = await setup();
      srv = await startServer(kind, env.engine.path, env.dir);
      base = srv.base;
    });
    after(async () => {
      await srv?.stop();
      await env?.cleanup();
    });

    test("open until a password is set", async () => {
      assert.deepEqual((await req(base, "/api/auth")).body, { required: false, signed_in: true });
      assert.equal((await req(base, "/api/status")).status, 200);
    });

    test("too short a password is refused", async () => {
      const r = await req(base, "/api/auth/password", { body: { new: "abc" } });
      assert.equal(r.status, 400);
      assert.match(r.body.error, /at least 6/);
      assert.equal((await req(base, "/api/auth/password", { body: { new: 12345678 } })).status, 400);
    });

    let cookie = "";
    test("setting one keeps this browser signed in and closes the rest", async () => {
      const r = await req(base, "/api/auth/password", { body: { new: "correct horse" } });
      assert.equal(r.status, 200);
      assert.deepEqual(r.body, { required: true, signed_in: true });
      cookie = sessionCookie(r);
      assert.ok(cookie);
      const set = r.headers.getSetCookie()[0];
      assert.match(set, /; Path=\/; HttpOnly; SameSite=Strict; Max-Age=2592000$/);
      assert.equal((await req(base, "/api/status", { headers: { Cookie: cookie } })).status, 200);
      const no = await req(base, "/api/status");
      assert.deepEqual([no.status, no.body], [401, { error: "sign in needed", auth: true }]);
      assert.deepEqual((await req(base, "/api/auth")).body, { required: true, signed_in: false });
    });

    test("forged and expired-looking cookies are refused", async () => {
      const [k, v] = cookie.split("=");
      const [exp, nonce, sig] = v.split(".");
      for (const bad of [`${exp}.${nonce}.${"0".repeat(64)}`, `${Number(exp) + 1}.${nonce}.${sig}`, `1.${nonce}.${sig}`, "x"]) {
        assert.equal((await req(base, "/api/status", { headers: { Cookie: `${k}=${bad}` } })).status, 401, bad);
      }
    });

    test("HTTP Basic for scripts", async () => {
      assert.equal((await req(base, "/api/status", { headers: BASIC("correct horse") })).status, 200);
      assert.equal((await req(base, "/api/status", { headers: BASIC("wrong") })).status, 401);
    });

    test("sign in, then out", async () => {
      assert.equal((await req(base, "/api/auth/login", { body: { password: "nope" } })).status, 401);
      const r = await req(base, "/api/auth/login", { body: { password: "correct horse" } });
      assert.equal(r.status, 200);
      const c = sessionCookie(r);
      assert.deepEqual((await req(base, "/api/auth", { headers: { Cookie: c } })).body, { required: true, signed_in: true });
      const out = await req(base, "/api/auth/logout", { method: "POST", headers: { Cookie: c } });
      assert.match(out.headers.getSetCookie()[0], /^kestrel_session=; .*Max-Age=0/);
    });

    test("changing needs the current password", async () => {
      const r = await req(base, "/api/auth/password", { body: { current: "nope", new: "battery staple" }, headers: { Cookie: cookie } });
      assert.equal(r.status, 401);
      const no = await req(base, "/api/auth/password", { body: { current: "correct horse", new: "battery staple" } });
      assert.equal(no.status, 401); // not signed in
      const ok = await req(base, "/api/auth/password", {
        body: { current: "correct horse", new: "battery staple" }, headers: { Cookie: cookie },
      });
      assert.equal(ok.status, 200);
      // The old session is gone (new signing key); the new cookie works.
      assert.equal((await req(base, "/api/status", { headers: { Cookie: cookie } })).status, 401);
      cookie = sessionCookie(ok);
      assert.equal((await req(base, "/api/status", { headers: { Cookie: cookie } })).status, 200);
    });

    test("five wrong passwords: that address waits", async () => {
      for (let i = 0; i < 5; i++) await req(base, "/api/auth/login", { body: { password: `wrong${i}` } });
      const r = await req(base, "/api/auth/login", { body: { password: "battery staple" } });
      assert.equal(r.status, 429);
      assert.equal((await req(base, "/api/status")).status, 429);
      // A browser that is already signed in carries on.
      assert.equal((await req(base, "/api/status", { headers: { Cookie: cookie } })).status, 200);
    });

    test("while blocked, the password cannot be changed either", async () => {
      const r = await req(base, "/api/auth/password", {
        body: { current: "battery staple", new: "" }, headers: { Cookie: cookie },
      });
      assert.equal(r.status, 429);
    });
  });
}

// Both servers on one box, one after the other: the password file and the
// session cookies of one work with the other.
if (kinds().length === 2) {
  describe("node and python share the password", () => {
    test("set on one, accepted by the other (both ways)", async () => {
      for (const [first, second] of [["python", "node"], ["node", "python"]] as const) {
        const env = await setup();
        try {
          const a = await startServer(first, env.engine.path, env.dir);
          const set = await req(a.base, "/api/auth/password", { body: { new: "shared secret" } });
          assert.equal(set.status, 200);
          const cookie = sessionCookie(set);
          await a.stop();
          const b = await startServer(second, env.engine.path, env.dir);
          try {
            assert.equal((await req(b.base, "/api/status")).status, 401, `${second} wants a password`);
            assert.equal((await req(b.base, "/api/status", { headers: { Cookie: cookie } })).status, 200,
              `${first}'s cookie works on ${second}`);
            assert.equal((await req(b.base, "/api/status", { headers: BASIC("shared secret") })).status, 200,
              `${first}'s password works on ${second}`);
            const r = await req(b.base, "/api/auth/password", { body: { current: "shared secret", new: "" }, headers: { Cookie: cookie } });
            assert.deepEqual(r.body, { required: false, signed_in: true });
          } finally {
            await b.stop();
          }
        } finally {
          await env.cleanup();
        }
      }
    });
  });
}
