# Timing: a minimal box with soft real-time

Kestrel runs on Ubuntu's normal kernel. It does not need a real-time kernel,
because the deadlines that matter are kept in hardware: frames go out on the
display's refresh (the GPU flips at vblank), the DeckLink card has its own
clock, and ALSA plays from a 100 ms buffer. The CPU only has to keep the queues
in front of them filled, and the present lane never waits for slow work (it
repeats or blends instead). What helps is keeping the box quiet and giving the
few timing threads priority. Kestrel does the second part by itself.

## What Kestrel does by itself

**Real-time priority for the timing threads only.** `kestreld` raises three
kinds of thread to `SCHED_FIFO`:

| Thread | Priority | Why |
|---|---|---|
| `kestrel-present` (the engine's main loop) | 40 | a late frame is visible judder |
| `kestrel-capture` (the DeckLink callback, or the V4L2 capture thread) | 35 | the card drops frames if the callback runs late |
| `kestrel-audio` (feeds the receiver) | 30 | an underrun is a click; ALSA's buffer gives it most slack |

Everything else (video and audio decoding, motion estimation, the control
socket, GPU driver threads) stays at normal priority, so heavy or stuck work
can never starve the rest of the system. Threads started by a raised thread are
normal again (`SCHED_RESET_ON_FORK`). All priorities stay below 50, where the
kernel's interrupt threads run, and the kernel's own safety net (real-time
threads get at most 95 % of a CPU) stays on.

The service grants this with `LimitRTPRIO=49`; nothing runs as root. Check it:

```sh
journalctl -u kestreld | grep realtime     # "present thread: real-time priority 40"
ps -eLo tid,cls,rtprio,comm | grep kestrel  # FF 40 kestrel-present, ...
```

A warning `no real-time priority … check LimitRTPRIO` means a unit override
removed the limit. Run by hand (development), the engine says the same at info
level and works at normal priority.

**CPU wake-up latency while a picture is shown.** While a source plays on a
display, `kestreld` holds a 50 µs CPU latency limit (`/dev/cpu_dma_latency`),
so the CPU does not drop into deep sleep states between frames. Idle, with no
input, the limit is released and the CPU can sleep. The package's udev rule
(`/usr/lib/udev/rules.d/60-kestrel.rules`) lets the `kestrel` group open the
device; nothing else changes.

Both can be changed with a unit override (`sudo systemctl edit kestreld`):

```ini
[Service]
ExecStart=
ExecStart=/usr/bin/kestreld -c /etc/kestrel/kestrel.json --socket /run/kestrel/kestreld.sock --cpu-latency-us off
```

| Flag | |
|---|---|
| `--no-realtime` | every thread at normal priority |
| `--cpu-latency-us N` | the limit while playing (default 50; `0` = never sleep, warmest; `off` = no limit) |

## A minimal box

For direct output (`docs/install.md`, step 3) the box needs no desktop. Start
from **Ubuntu Server 24.04**, and in the installer choose:

- **Ubuntu Server (minimized)**
- **Install OpenSSH server** (you set the box up from another computer)
- no featured snaps

Then install only what Kestrel needs: the NVIDIA driver (step 1), Kestrel
(step 2), Blackmagic's Desktop Video for capture (step 4). Optional:

```sh
sudo snap list 2>/dev/null && sudo apt purge -y snapd   # if no snap is in use
sudo systemctl disable --now ModemManager 2>/dev/null   # nothing to dial
```

Security updates still come through `unattended-upgrades`. It runs in the
background at normal priority and does not disturb the timing threads; it
reboots only if you configured it to.

With Kodi, Kodi needs a desktop, so start from Ubuntu Desktop (minimal
installation) instead; the rest of this page still applies.

**Secure Boot.** The NVIDIA and Blackmagic kernel modules are built on the box
(DKMS). With Secure Boot on, the installer asks for a password and the next
boot shows a blue *MOK management* screen: choose *Enroll MOK* and enter it,
or the modules will not load (`nvidia-smi` then finds no GPU). With Secure Boot
off, nothing to do.

## Optional box settings

These help a little; none is required. Try them if the measurements below show
late frames.

**Full preemption.** Ubuntu 24.04's kernel can switch to full preemption at
boot (no other kernel needed):

```sh
echo 'GRUB_CMDLINE_LINUX_DEFAULT="$GRUB_CMDLINE_LINUX_DEFAULT preempt=full"' |
    sudo tee /etc/default/grub.d/kestrel.cfg
sudo update-grub && sudo reboot
sudo dmesg | grep -i 'dynamic preempt'    # "Dynamic Preempt: full"
```

Undo: `sudo rm /etc/default/grub.d/kestrel.cfg && sudo update-grub`.

**CPU clock.** Keeps the CPU at full speed instead of ramping up when a frame
arrives. Costs some power on a box that runs all day.

```sh
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor   # see what it is now
sudo tee /etc/systemd/system/cpu-performance.service >/dev/null <<'EOF'
[Unit]
Description=CPU governor: performance
[Service]
Type=oneshot
ExecStart=/bin/sh -c 'for g in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do echo performance > "$g"; done'
[Install]
WantedBy=multi-user.target
EOF
sudo systemctl enable --now cpu-performance
```

Undo: `sudo systemctl disable --now cpu-performance` and reboot.

**Reserved CPU cores** (`isolcpus`, `nohz_full`): not recommended yet. They only
help when the timing threads are pinned to the reserved cores, which Kestrel
does not do. If measurements ever call for it, it will be added to the engine
first.

## Measuring

Judge changes by Kestrel's own counters, during a film, before and after:

```sh
curl -s http://box:8080/api/status | jq .counters   # dropped, late_refreshes, flow_late, presented
```

`dropped` frames and the frame-time graph in the web UI are what you see on the
screen. `late_refreshes` counts the times the display queue ran dry, so the
display showed a frame twice (estimated from the clock: Kestrel falls a whole
refresh behind). If it climbs during films, raise **Finished frames waiting for the screen**
(`output.queue_frames`, Display page) one step at a time, or find the slow stage
with the GPU times below.

Where the time goes on the GPU:

```sh
curl -s http://box:8080/api/status | jq .timings_ms.gpu
```

`per_refresh` is the GPU time one display refresh costs (interpolation,
tone mapping and scaling, warp, plus each source frame's upload and
measurement spread over the refreshes it covers); `budget` is the refresh
itself (8.3 ms at 120 Hz). Above about 80 % of the budget, frames start to be
dropped whenever anything else needs the GPU (motion estimation, the desktop).
The CPU times next to it (`render`, `present`…) only measure handing the work
to the GPU. GPU times arrive a frame or two late and are averages. For a full record, a frame trace (`docs/debugging.md`) logs every
frame's timings.

To measure the box's scheduling delay on its own (no Kestrel needed):

```sh
sudo apt install rt-tests
sudo cyclictest --mlockall --smp --priority=40 --interval=1000 --duration=10m -q
```

`Max` is the worst wake-up delay in µs. At 120 Hz a frame lasts 8,333 µs; a few
hundred µs is harmless because of the queue in front of the display.

## Trying a real-time kernel

Possible, but **not supported**: NVIDIA does not support its driver on
real-time (PREEMPT_RT) kernels, and the module refuses to build on one unless
forced. The Blackmagic driver is not known to be tested on one either. If you
want to compare anyway, install it next to the normal kernel so you can always
boot back.

On 24.04 the real-time kernel comes with Ubuntu Pro (free for personal use on
up to 5 machines); from 26.04 it is in the normal archive (`ubuntu-realtime`).

```sh
sudo pro attach                                  # 24.04 only
sudo pro enable realtime-kernel --access-only    # 24.04 only: repository, no install yet
sudo apt install ubuntu-realtime
# The NVIDIA module has to be forced onto it (unsupported):
sudo IGNORE_PREEMPT_RT_PRESENCE=1 dkms autoinstall -k <realtime kernel version>
```

Make the boot menu visible (`GRUB_TIMEOUT_STYLE=menu`, `GRUB_TIMEOUT=5` in
`/etc/default/grub`, then `sudo update-grub`) and choose the kernel under
*Advanced options*. Play the same film on both kernels and compare the counters
above. If the GPU hangs, the picture freezes or the driver logs errors, boot the
normal kernel and `sudo apt purge ubuntu-realtime`.
