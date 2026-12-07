// SPDX-License-Identifier: GPL-3.0-or-later
// Builds the web demo into demo/dist: Kestrel's built web UI (ui/kestrel_ui/web,
// from web/) plus the simulated engine (mock.js) and the recorded material.
// Node only, no packages:  node demo/build.mjs
import { createHash } from "node:crypto";
import { cpSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const web = join(here, "..", "ui", "kestrel_ui", "web");
const out = join(here, "dist");
if (!existsSync(join(web, "index.html"))) throw new Error("no built web UI in ui/kestrel_ui/web (cd web && npm run build)");

rmSync(out, { recursive: true, force: true });
cpSync(web, out, { recursive: true });
mkdirSync(join(out, "data"), { recursive: true });
for (const f of ["mock.js", "demo.css"]) cpSync(join(here, f), join(out, f));
// Recorded material under names that change with the contents, so it can be
// cached for good (vercel.json) and a new recording is never hidden by an old copy.
const files = {};
for (const f of readdirSync(join(here, "data")).filter((f) => f.endsWith(".json"))) {
  const body = readFileSync(join(here, "data", f));
  const hashed = f.replace(/\.json$/, `.${createHash("sha256").update(body).digest("hex").slice(0, 10)}.json`);
  writeFileSync(join(out, "data", hashed), body);
  files[`data/${f}`] = `data/${hashed}`;
}

// The simulated engine must load before the app (a classic script runs before
// the module one).
let html = readFileSync(join(web, "index.html"), "utf8");
for (const s of ["<title>Kestrel</title>", "</head>"])
  if (!html.includes(s)) throw new Error(`index.html changed: "${s}" not found`);
html = html
  .replace("<title>Kestrel</title>", '<title>Kestrel demo</title>\n<meta name="description" content="Kestrel, an open-source video processor: web UI demo on recorded frames.">')
  .replace("</head>", `<link rel="stylesheet" href="./demo.css">\n<script>window.KESTREL_DEMO_FILES = ${JSON.stringify(files)};</script>\n<script src="./mock.js"></script>\n</head>`);
writeFileSync(join(out, "index.html"), html);
console.log(`demo built in ${out}`);
