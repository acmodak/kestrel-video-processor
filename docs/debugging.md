# Debugging the pipeline

Everything below is also on the web UI's Debug page.

## Logs

Both programs write one line per message:

```
08:52:01.795 warn  ffmpeg    hardware decoder cannot handle this stream; decoding on the CPU
time         level module    message
```

- **Where:** under systemd, in the journal:
  `journalctl -u kestreld -u kestrel-ui -f`. Lines carry the journal's
  priority, so `journalctl -u kestreld -p warning` shows only problems (the
  journal adds the time; the lines then have none of their own). Run by hand,
  they go to the terminal with the local time.
- **Levels:** `log_level` (web UI, System → Logs; or `-v` for debug when run
  by hand) is `debug`, `info` (default), `warn` or `error`, and changes at
  once. Debug adds every decision worth seeing while chasing a problem: each
  motion pair's consistency and speed, FFmpeg's own chatter. kestrel-ui has
  `--log-level`.
- **Repeats:** the same message within 5 seconds is printed once, then
  `(last message repeated N more times)`.
- **Modules:** `engine`, `gpu`, `placebo` (libplacebo), `ffmpeg` (Kestrel's
  file and decoder handling), `libav` (FFmpeg's own messages: its errors are
  logged as info, since many are routine probing; Kestrel warns about the
  consequences itself), `flow`, `ncnn`, `tensorrt`, `subs`, `osd`, `audio`,
  `capture`, `projector`, `calib`; in kestrel-ui `server`, `settings`,
  `auth`, `room`, `automation`, `backup`.
- **What kestrel-ui logs:** sign-in failures with the address (never the
  password) and lockouts, password set or removed, room triggers that fire
  or fail (passwords in trigger URLs are left out), automation clients,
  saves / reverts / profiles / backups / LUTs, an engine that stops
  answering and comes back, and any internal error with its traceback (the
  request then gets a 500).
- **In the web UI:** System → **Logs** shows the last 2,000 lines of each
  program, newest first, filtered by level, source and text, and **Download
  for a bug report** saves both logs with the engine status as one text file
  (no settings: they can hold the projector password). The same over HTTP:
  `GET /api/logs?engine_after=SEQ&ui_after=SEQ` and `GET /api/logs/download`;
  on the control socket: `{"cmd":"log","after":SEQ}`.

Per-frame detail is not in the log (it would be 120 lines a second): use
the trace below, the status counters and the Debug page's timings.

### Keeping the size down

Kestrel runs for months, so nothing it logs can grow without end:

| What | Limit |
|---|---|
| Lines per module | bursts of 200, then 50 a second; extra lines are counted (`(N lines dropped …)`), not written |
| Repeated lines | printed once per 5 s with a count |
| Debug level | turns itself back to info after `log_debug_hours` (default 24; 0 = stays on) |
| The journal | per service at most 5,000 lines per 30 s (the units' `LogRateLimit…`); the journal's own size cap (Ubuntu: 10 % of the disk, at most 4 GB, oldest removed first) |
| Web UI memory | the last 2,000 lines of each program |
| Frame trace | stops by itself at 256 MB (`max_mb` in the trace command, up to 4 GB) |
| Daily log files | at most 200 MB a day; moved away or deleted after the day (below) |

To see or set the journal's size on the box:

```sh
journalctl --disk-usage
sudo journalctl --vacuum-size=500M        # shrink it now
# a lasting cap for the whole box (every service, not only Kestrel):
sudo mkdir -p /etc/systemd/journald.conf.d
printf '[Journal]\nSystemMaxUse=500M\n' | sudo tee /etc/systemd/journald.conf.d/size.conf
sudo systemctl restart systemd-journald
```

### Daily log files

kestrel-ui writes every day's lines of both programs to
`/var/lib/kestrel/logs/kestrel-YYYY-MM-DD.log`. After midnight the day's file
is compressed (`.gz`, unless switched off) and **moved to the folder set on
the Logs page**; with no folder it is **deleted**. Days left over from a
power-off are handled at the next start.

- The folder is usually a NAS share mounted on the box, e.g. in
  `/etc/fstab`: `//nas/logs /mnt/nas/kestrel-logs cifs credentials=/etc/nas.cred,uid=kestrel,gid=kestrel,_netdev,nofail 0 0`
  (NFS works the same way). The `kestrel` user must be able to write there:
  the page's **Test** button checks it, and saving checks it again.
- If the folder can't be written (NAS off, share not mounted), the file waits
  on the box and is tried every hour; after 7 days it is deleted and the log
  says so.
- **Keep there for** removes Kestrel's own `kestrel-YYYY-MM-DD.log[.gz]` files
  older than that many days from the folder (0 keeps them all); nothing else
  in the folder is touched.
- Lines are collected while kestrel-ui runs; if it is stopped, the journal
  still has them. API: `GET/POST /api/logs/files`, `POST /api/logs/files/test`,
  `POST /api/logs/files/move`.

Sending logs to another machine as they happen (a syslog server, Graylog,
Loki) is a job for the box's own tools: rsyslog forwarding or
`systemd-journal-upload`. Kestrel's lines arrive there with their journal
priority.

## Offline runs

File outputs never drop frames and wait for motion estimation, so runs are
repeatable:

```sh
kestreld -c config/kestrel.json -i file:clip.mkv -o y4m:/tmp/out.y4m -n 240 -v
mpv /tmp/out.y4m        # or: ffmpeg -i /tmp/out.y4m frame%04d.png
```

## Talking to a running engine

```sh
echo '{"cmd":"status"}' | socat - UNIX-CONNECT:/run/kestrel/kestreld.sock | jq .
curl -s http://box:8080/api/status | jq .timings_ms
```

| Need | Command |
|---|---|
| Per-stage time (ms/frame) | `{"cmd":"timings"}` |
| GPU time per stage (ms): `upload`, `upscale` (AI upscaling), `measure` per source frame; `synth`, `render`, `warp` per refresh; `per_refresh` (all of it, spread over the refreshes) against `budget` (one refresh) | `status` → `timings_ms.gpu` |
| Recent log lines (`seq`, `time`, `level`, `module`, `message`) | `{"cmd":"log","after":0}` |
| Per-frame log: A, B, t, synthesised?, flow used?, fallback, peak, target, cut, shot return, scene floor, scene target (`scene_target`, nits; 0 = off), frame average (`average`), timings | `{"cmd":"trace","path":"/tmp/trace.jsonl"}` (empty path stops) |
| Save a stage as a PFM image | `{"cmd":"tap","stage":"working\|flow\|synth\|final","path":"/tmp/x.pfm"}` |
| Save one synthesis step completely (both frames, both motion fields, result, t) | `{"cmd":"tap","stage":"synthset","path":"/tmp/ss"}` → `/tmp/ss.{a,b,out,fwd,bwd}.pfm` + `/tmp/ss.json` |
| Switch a stage off | `{"cmd":"bypass","interp":true}` (also `tonemap`, `warp`, `lut`) |
| Time an AI upscaler that is too slow, without it being switched off | `{"cmd":"bypass","ai_limit":true}`; its state, reason and time: `status` → `ai_upscaling` |
| Hold the picture / step | `{"cmd":"freeze","on":true}`, `{"cmd":"step","n":1}` |

For offline runs, which finish too quickly to tap over the socket, use
`kestreld --tap STAGE:PATH@N` (taken once N frames have been shown), e.g.
`--tap synthset:/tmp/ss@20`; `tools/train/check_synth.py /tmp/ss` then checks
the training tools' copy of the synthesis against it (`docs/training.md`).

Tapped images are linear float files in the working space (BT.2020 / PQ code
values); the `flow` tap holds motion x / y (pixels at flow resolution) in red and
green and the forward/backward inconsistency in blue.

## Reading a trace

```sh
jq -r 'select(.fallback) | "\(.out) \(.fallback)"' /tmp/trace.jsonl | sort -k2 | uniq -c -f1
jq -s 'map(.ms.frame) | max' /tmp/trace.jsonl
```

- `fallback: "flow-late"` — motion estimation did not finish in time: lower
  `interp.flow_width` or use the TensorRT back end.
- `fallback: "scene-cut"` — expected: no blending across cuts.
- `ms.frame` above the refresh period — the present loop is too slow. Look
  at `ms.render` and `ms.synth` (work), not `ms.wait`: on a display, `wait` is
  the time until the screen hands over the next buffer, so it grows to fill
  whatever the work leaves of a refresh. A large `wait` is healthy.

When reporting a problem, attach a trace and a few taps from the moment.

## Smoke tests and CI

`scripts/ci-smoke.sh build` runs the engine end to end without a screen and
prints PASS or FAIL per check: test pattern, HDR10 file with motion
interpolation (counters must show no drops and four of five frames made),
six output frames compared with `tests/data/ref_*.png` (PSNR of at least
45 dB; same driver gives identical frames), a paced real-time run, the control
socket, an X11 window under Xvfb, and Dolby Digital, DTS and DD+ bitstream
round trips. Mismatching frames are saved to `out/got_N.png`.

It runs on any Vulkan driver. On a machine without a GPU it uses Mesa's
software driver (lavapipe), which is far too slow for real time: there the
paced run is reported, not judged. GitHub Actions does this on every pull request
and on `main`, in two halves side by side (`--part 1` and `--part 2`; without
`--part`, everything runs).

## Known issue: contrast recovery on lavapipe

With `tonemap.contrast_recovery` above 0, libplacebo's output on lavapipe
changes from run to run, with blocky patches (plain FFmpeg with its libplacebo
filter does the same, so it is not Kestrel's code). The smoke tests turn
contrast recovery off for that reason. On a real GPU, if you see flickering
blocks in bright detail, set contrast recovery to 0 and report it with a `tap`
of the frame.


## Letting Claude look at the box

`tools/claude` is a Claude Code plugin marketplace with one plugin,
**kestrel-debug**: a small tool server (Python standard library only) that
lets a Claude Code session on the box check the engine's status and
counters, record a trace, look at any pipeline stage (a 1:1 crop or the
whole frame), and read the journal, driver, GPU, display, audio and thread
state. It is read-only unless you allow control (below).

Set up once, on the box, as your own user:

```sh
sudo usermod -aG kestrel,systemd-journal $USER      # then log out and back in
curl -fsSL https://claude.ai/install.sh | bash        # Claude Code
claude plugin marketplace add /usr/local/share/kestrel/tools/claude   # /usr/share/... for the .deb
claude plugin install kestrel-debug@kestrel
```

(From a source checkout, `~/kestrel-video-processor/tools/claude` works too.)
Then start `claude` on the box while a film plays and describe what you see;
it starts with `kestrel_overview`.

- **Read-only by default.** Web UI → Security → **Remote debugging** sets
  what the tools may do:
  - **Off**: every tool refuses.
  - **Read** (default): look only.
  - **Control**: also the commands that change the picture or playback
    (bypass, freeze, step, pause, seek, unsaved settings, revert, key). It
    needs a web UI password, and always ends: after 1 or 4 hours, or when the
    box restarts; then it's back to Read. Each control command is written to
    the engine's log (module `remote`, with the box user who ran Claude) and
    listed on that page.

  An admin can fix the level instead with `/etc/kestrel/remote-debug.json`:
  `{"access": "off"}`, `"read"` or `"control"` (the older
  `{"allow_control": true}` still means control). While that file exists the
  web UI shows the level but can't change it.
- **Never offered:** saving settings, stopping the engine, projector
  commands, reading `auth.json`, a free shell. Passwords, secrets and tokens
  are blanked in every answer.
- Trace and tap files go to `/run/kestrel` or `/tmp` only.

## Letting an agent session use sudo for a while

An agent working on the box (Claude Code over SSH) can't type your sudo
password. To let it install builds, restart services, mount shares or run
bpftrace while it investigates, grant passwordless sudo for a set time:

    scripts/agent-sudo.sh 2h       # asks for your password once
    scripts/agent-sudo.sh status   # when it ends
    scripts/agent-sudo.sh off      # end it now

The grant is full root for the user who ran it, and it always ends: at the
time given, with `off`, or at the next reboot. It is one rule,
/etc/sudoers.d/zz-agent-sudo, checked with visudo before it goes in; a
systemd timer removes it at the end, and /etc/tmpfiles.d/agent-sudo.conf
removes it at every boot. It works with classic sudo and with sudo-rs
(Ubuntu 26.04's default). Tell the agent to use `sudo -n`, so it stops
instead of waiting for a password once the grant has ended.
