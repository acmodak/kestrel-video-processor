// SPDX-License-Identifier: GPL-3.0-or-later
// Builds the web demo into demo/dist: Kestrel's built web UI (ui/kestrel_ui/web,
// from web/) plus the simulated engine (mock.js) and the recorded material.
// Node only, no packages:  node demo/build.mjs
import { cpSync, existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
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
cpSync(join(here, "data"), join(out, "data"), { recursive: true });

// The simulated engine must load before the app (a classic script runs before
// the module one).
let html = readFileSync(join(web, "index.html"), "utf8");
for (const s of ["<title>Kestrel</title>", "</head>"])
  if (!html.includes(s)) throw new Error(`index.html changed: "${s}" not found`);
html = html
  .replace("<title>Kestrel</title>", '<title>Kestrel demo</title>\n<meta name="description" content="Kestrel, an open-source video processor: web UI demo on recorded frames.">')
  .replace("</head>", '<link rel="stylesheet" href="./demo.css">\n<script src="./mock.js"></script>\n</head>');
writeFileSync(join(out, "index.html"), html);
console.log(`demo built in ${out}`);
