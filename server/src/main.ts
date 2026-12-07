// SPDX-License-Identifier: GPL-3.0-or-later
// kestrel-ui on Node: `node server/src/main.ts --help`. Same options as the
// Python `python3 -m kestrel_ui`. Needs Node 22.18 or later (it runs the
// TypeScript sources directly; no build step).

import { join } from "node:path";
import { parseArgs } from "node:util";
import { Auth } from "./auth.ts";
import { EngineClient } from "./engine.ts";
import * as logs from "./logs.ts";
import { Api, makeServer, VERSION } from "./server.ts";

const HELP = `usage: kestrel-ui [options]

Web UI for the Kestrel video processor.

  --socket PATH      kestreld control socket (default /run/kestrel/kestreld.sock)
  --bind ADDR        default 0.0.0.0
  --port N           default 8080
  --profiles DIR     profile directory (default /var/lib/kestrel/profiles)
  --luts DIR         calibration LUT directory (default /var/lib/kestrel/luts)
  --state DIR        base settings, backups, room set-up, password (default /var/lib/kestrel)
  --web DIR          the built web UI (default ui/kestrel_ui/web in this checkout)
  --log-level L      debug | info | warn | error (default info)
  --set-password     set the web UI / automation password and exit
  --clear-password   remove the password and exit (if it is forgotten)
  --version
`;

/** Read a line from the terminal without showing it. */
function askHidden(prompt: string): Promise<string> {
  return new Promise((resolve, reject) => {
    const input = process.stdin;
    process.stderr.write(prompt);
    if (!input.isTTY) {
      let text = "";
      input.setEncoding("utf8");
      const onData = (c: string) => {
        text += c;
        const i = text.indexOf("\n");
        if (i >= 0) {
          input.off("data", onData);
          input.pause();
          resolve(text.slice(0, i).replace(/\r$/, ""));
        }
      };
      input.on("data", onData);
      input.once("end", () => resolve(text));
      return;
    }
    let text = "";
    input.setRawMode(true);
    input.setEncoding("utf8");
    input.resume();
    const onData = (c: string) => {
      for (const ch of c) {
        if (ch === "\r" || ch === "\n") {
          input.setRawMode(false);
          input.off("data", onData);
          input.pause();
          process.stderr.write("\n");
          return resolve(text);
        }
        if (ch === "\u0003") {
          input.setRawMode(false);
          process.stderr.write("\n");
          return reject(new Error("cancelled"));
        }
        if (ch === "\u007f" || ch === "\b") text = [...text].slice(0, -1).join("");
        else text += ch;
      }
    };
    input.on("data", onData);
  });
}

async function main() {
  const { values: a } = parseArgs({
    options: {
      socket: { type: "string", default: "/run/kestrel/kestreld.sock" },
      bind: { type: "string", default: "0.0.0.0" },
      port: { type: "string", default: "8080" },
      profiles: { type: "string", default: "/var/lib/kestrel/profiles" },
      luts: { type: "string", default: "/var/lib/kestrel/luts" },
      state: { type: "string", default: "/var/lib/kestrel" },
      web: { type: "string", default: new URL("../../ui/kestrel_ui/web", import.meta.url).pathname },
      "log-level": { type: "string", default: "info" },
      "set-password": { type: "boolean", default: false },
      "clear-password": { type: "boolean", default: false },
      version: { type: "boolean", default: false },
      help: { type: "boolean", short: "h", default: false },
    },
  });
  if (a.help) return void process.stdout.write(HELP);
  if (a.version) return void process.stdout.write(`kestrel-ui ${VERSION} (Node ${process.versions.node})\n`);
  const level = a["log-level"] as logs.Level;
  if (!logs.LEVELS.includes(level)) throw new Error(`--log-level must be one of ${logs.LEVELS.join(", ")}`);
  const port = Number(a.port);
  if (!Number.isInteger(port) || port < 0 || port > 65535) throw new Error("--port must be 0 to 65535");

  if (a["set-password"] || a["clear-password"]) {
    const auth = new Auth(join(a.state, "auth.json"));
    if (a["clear-password"]) {
      await auth.setPassword("");
      console.log("Password removed: the web UI and the automation server are open again.");
      return;
    }
    const pw = await askHidden("New password: ");
    if (pw !== (await askHidden("Again: "))) throw new Error("The two passwords differ.");
    await auth.setPassword(pw);
    console.log("Password set: everyone else is signed out.");
    return;
  }

  logs.setup(level);
  const api = new Api(new EngineClient(a.socket), new Auth(join(a.state, "auth.json")));
  const server = makeServer({ api, webDir: a.web });
  server.listen(port, a.bind, () => {
    const addr = server.address();
    const p = typeof addr === "object" && addr ? addr.port : port;
    logs.get("server").info(`web UI on http://${a.bind}:${p}/ (engine: ${a.socket})`);
  });
  const stop = () => server.close(() => process.exit(0));
  process.on("SIGTERM", stop);
  process.on("SIGINT", stop);
}

main().catch((e: Error) => {
  process.stderr.write(`kestrel-ui: ${e.message}\n`);
  process.exit(1);
});
