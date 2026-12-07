// SPDX-License-Identifier: GPL-3.0-or-later
// Builds the web demo into demo/dist: Kestrel's own web UI files plus the
// simulated engine (mock.js) and the recorded material. Node only, no packages.
//   node demo/build.mjs
import { cpSync, mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const web = join(here, "..", "ui", "kestrel_ui", "web");
const out = join(here, "dist");

rmSync(out, { recursive: true, force: true });
mkdirSync(join(out, "data"), { recursive: true });
for (const f of ["app.js", "style.css"]) cpSync(join(web, f), join(out, f));
for (const f of ["mock.js", "demo.css"]) cpSync(join(here, f), join(out, f));
cpSync(join(here, "data"), join(out, "data"), { recursive: true });

let html = readFileSync(join(web, "index.html"), "utf8");
const must = (s) => { if (!html.includes(s)) throw new Error(`index.html changed: "${s}" not found`); };
must('<script src="app.js"></script>');
must('<link rel="stylesheet" href="style.css">');
must("<title>Kestrel</title>");
html = html
  .replace("<title>Kestrel</title>", "<title>Kestrel demo</title>\n<meta name=\"description\" content=\"Kestrel, an open-source video processor: web UI demo on recorded frames.\">")
  .replace('<link rel="stylesheet" href="style.css">', '<link rel="stylesheet" href="style.css">\n<link rel="stylesheet" href="demo.css">')
  .replace('<script src="app.js"></script>', '<script src="mock.js"></script>\n<script src="app.js"></script>');
writeFileSync(join(out, "index.html"), html);
console.log(`demo built in ${out}`);
