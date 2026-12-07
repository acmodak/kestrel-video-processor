// SPDX-License-Identifier: GPL-3.0-or-later
// Builds the web UI into ui/kestrel_ui/web, which kestrel-ui serves. Relative
// paths, so the same build works at any address (the box, the demo, a subpath).
// `npm run dev` proxies /api to a kestrel-ui on localhost:8080 (KESTREL_UI to change it).
import react from "@vitejs/plugin-react";
import { defineConfig } from "vite";

export default defineConfig({
  base: "./",
  plugins: [react()],
  build: {
    outDir: "../ui/kestrel_ui/web",
    emptyOutDir: true,
    assetsDir: "assets",
    chunkSizeWarningLimit: 400,
  },
  server: {
    proxy: { "/api": process.env.KESTREL_UI || "http://localhost:8080" },
  },
});
