# kestrel-debug

Tools for Claude to inspect a running Kestrel box: engine status and
counters, logs, the journal, driver and hardware checks, the `kestrel-diag`
report, and the picture itself (the engine's preview, or any pipeline stage).

Runs on the box as the user who starts Claude Code there; Python 3 standard
library only. That user needs groups `kestrel` (engine socket) and
`systemd-journal` (journal).

- Three access levels, chosen in the web UI (Security → Remote debugging):
  **off** (every tool refuses), **read** (the default) and **control** (also
  bypass, freeze, step, pause, seek, unsaved settings, revert, key). Control
  always ends, after 1 or 4 hours or when the box restarts, and needs a web
  UI password. Every control command is written to the engine's log and
  listed on that page.
- An admin file `/etc/kestrel/remote-debug.json` (`{"access": "off" | "read" |
  "control"}`, or the older `{"allow_control": true}`) overrides the web UI
  and locks it.
- Never offered: saving settings, stopping the engine, projector commands,
  reading `auth.json`, a free shell.
- Passwords, secrets and tokens are blanked in everything returned.

Set-up and use: `docs/debugging.md`, "Letting Claude look at the box".
Environment overrides: `KESTREL_SOCKET` (default
`/run/kestrel/kestreld.sock`), `KESTREL_DEBUG_POLICY` (default
`/etc/kestrel/remote-debug.json`), `KESTREL_DEBUG_UI_POLICY` (default
`/var/lib/kestrel/remote-debug.json`).
