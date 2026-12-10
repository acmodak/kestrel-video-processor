# kestrel-debug

Tools for Claude to inspect a running Kestrel box: engine status and
counters, logs, the journal, driver and hardware checks, the `kestrel-diag`
report, and the picture itself (the engine's preview, or any pipeline stage).

Runs on the box as the user who starts Claude Code there; Python 3 standard
library only. That user needs groups `kestrel` (engine socket) and
`systemd-journal` (journal).

- Read-only by default. Picture-changing commands (bypass, freeze, step,
  pause, seek, unsaved settings, revert, key) only with
  `{"allow_control": true}` in `/etc/kestrel/remote-debug.json`.
- Never offered: saving settings, stopping the engine, projector commands,
  reading `auth.json`, a free shell.
- Passwords, secrets and tokens are blanked in everything returned.

Set-up and use: `docs/debugging.md`, "Letting Claude look at the box".
Environment overrides: `KESTREL_SOCKET` (default
`/run/kestrel/kestreld.sock`), `KESTREL_DEBUG_POLICY` (default
`/etc/kestrel/remote-debug.json`).
