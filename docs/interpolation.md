# Motion interpolation

## How it works

For film at 24 → 120 Hz each pair of source frames needs four in-between
frames (t = 0.2, 0.4, 0.6, 0.8).

On a display, each refresh's time comes from the playback clock (the sound,
when there is any), whose phase against the film's frames is arbitrary. The
engine locks it: for a clean ratio (2x, 2.5x, 5x...) it shifts the cadence by a
constant of at most half a step (at 2.5x a tenth of a frame, ~4 ms, far below
lip-sync limits) so one refresh in five lands on a real frame, and re-centres
only if the clocks drift apart. Without it the positions could sit at 0.15,
0.35 ... 0.95 and no real frame would ever be shown.

1. **Motion estimation, once per pair, at reduced resolution**
   (`interp.flow_width`): forward motion A → B and backward motion B → A.
   Back ends: `cpu` (coarse-to-fine Lucas-Kanade, runs anywhere, the quality
   floor), `tensorrt` (RIFE on RTX 20xx and newer, the quality target),
   `ncnn` (RIFE on Vulkan: any GPU, including GTX 10xx), `nvof` (planned).
   `auto`, the default, picks the first that works in that order; which
   card uses which is in `docs/install.md`, step 5.
2. **Synthesis at full resolution on the GPU** (`src/gpu/synth.cpp`): each
   output pixel finds where it was in A and in B under locally straight motion,
   both are sampled, and they are blended by time and by a forward/backward
   consistency check. Where neither side is trustworthy (occlusions, text,
   thin patterns), the nearer real frame is shown instead.
   With RIFE (ncnn) the synthesis follows RIFE's own model instead: its motion
   from the in-between picture back to A and on to B, scaled to the output's
   time, and its **occlusion mask**, which says per pixel which of the two
   frames the in-between picture should come from. Where something is being
   covered or uncovered (a person walking behind a car) the pixel comes from
   the frame where it is visible, not a mix of both: a mix shows as a faint
   double image. RIFE's backward motion is just the forward one reversed, so
   the consistency check above can't see occlusions there; the mask does
   (`interp.occlusion_mask`, on by default; off gives the older blend for
   comparison).
3. **Never across a cut:** the look-ahead knows where scene cuts are.

`interp.strength` below 1 keeps some of the film's cadence; `interp.confidence`
sets how readily it falls back.

## An even rhythm at 24 -> 60

At 2.5 refreshes per film frame, film frames last 3 and 2 refreshes in turn
(3:2 pulldown). Two settings remove that beat. Neither does anything at whole
multiples (24 -> 48, 120), nor at full strength.

- `interp.even_motion` (on by default): **reduced strength keeps the film's own
  rhythm.** Pulling each made frame toward the nearer film frame moves in steps
  of 20, 70, 20, 70, 20 % of a film frame at half strength: a 12 Hz beat. The
  distance from even motion is a sawtooth, and the multiples of 24 Hz in its
  corners are more than 60 Hz can show, so 48 Hz comes back as 12 Hz. Instead
  the distance is a plain sine at 24 Hz, `t - a sin(2 pi t)`: steps of 32, 60,
  15, 60, 32 %. `a` grows as the strength falls and is at its highest (just
  before motion would run backwards) at 40 %; from there down to just above 0
  the motion stays the same. A made frame within 6 % of a film frame is that
  film frame, untouched: 3 of 5 refreshes at 40 % and below.
- `interp.even_film` (off by default): **film shown as film lasts evenly.**
  Where a pair is shown unsmoothed (strength 0, motion that can't be followed,
  slow scenes with `adapt_seconds`), the refresh in which the picture changes
  shows both frames, 75 % and 25 %, mixed as light. Every film frame then lasts
  2.5 refreshes. The price is a faint double image in 2 of 5 refreshes, most
  visible on fast motion. Never across a cut or flash, never for a pair that
  doesn't match (below 0.3, or unknown), and never on a paused picture. Counter
  `blended`, trace field `blend`.

The sine, the 40 % and the blend follow FilmFI
(github.com/FoLLgoTT/FilmFI, MIT licence); the code is Kestrel's own.

## Safeguards

- **Still areas keep the real frame** (`interp.still_px`, default 0.5 source
  pixels per frame). Where the motion at a pixel and one flow pixel around it,
  in both directions, is below this, the nearer real frame is shown instead of a
  made one. Burned-in titles, logos, a locked-off background and its film grain
  stay exactly as filmed instead of being mixed from two frames. 0 turns it off,
  and the output is then identical to before.
- **Motion that cannot be followed is treated like a cut** (`interp.flow_fail`,
  default 80 %). Each pair's motion is checked forward against backward; when
  more of the picture than this fails (a whip pan, a flash, a car whipping past
  the camera), the pair is shown as real frames, the same as at a cut. And the
  whole shot turns to film (real frames at the film's own cadence) as soon as
  one pair comes within 5 points of the limit, easing out over the two pairs
  before it. It stays film until the next cut, or until 2 s of motion 15 points
  or more under the limit. A single bad pair with the next one clearly fine
  is a cut the brightness check missed (motion across a cut never checks
  out): only that pair is shown as real frames, and the next shot stays
  smooth. Fading strength pair by pair instead gave the worst
  of both: frames held and skipped unevenly (stutter), and made frames that
  were still broken. Ordinary motion stays below ~30 % with RIFE; a fast car
  chase on a traced film reaches 45–78 %, which is where RIFE's
  made frames break up into smears and double edges. 50 catches those; 100
  turns it off.
- **Frames that don't match are shown as they are.** In a smooth shot, a pair
  whose two frames match below 0.3 once its motion is applied (the same
  `match` as for `cut_match`) is shown as real frames, like a cut, with no
  easing across it. Its motion can still check out: in a traced street scene,
  two pairs after a cut matched 0.21 and 0.16 with 33–45 % of the
  motion failing, and their made frames were broken. It never turns the shot to
  film, however many come in a row, and in a shot already shown as film it
  changes nothing. On the traced films, fast motion that interpolates well
  stayed above 0.4 (a 38-pair pan at 1.5–2.9: 0.61–0.96). An unknown match
  never counts. Off with `interp.flow_fail` at 100, like the shot latch.
- **A jump in light is not a cut** (`interp.cut_match`, default 0.6). The tone
  tracker marks a scene change wherever the average brightness jumps, and
  interpolation used to stop at every one of them, so flashing light (strobes,
  lightning, muzzle flashes, police lights) left long stretches of film
  cadence. Now, when a pair has a motion estimate, the analysis lane also
  measures how well the two frames match: their correlation once the motion is
  applied, and also block by block (about a 24th of the width) without it, the
  lower of the two. Correlation ignores a change of overall brightness, so a
  flash keeps a high value; a cut to another shot falls towards 0 whatever
  motion the estimator invented for it (the test clip's cut: 0.09). At or above
  `cut_match` the brightness cut is ignored for motion and the pair is made as
  usual. Below it, or with no estimate, or when either frame is too flat to
  judge (a fade, a full-screen white flash), it stays a cut. Fast motion lowers
  the block check, so a flash during a whip pan stays a cut too, the safe side.
  The tone curve still treats every brightness cut as a scene change. 1 turns
  it off (the earlier behaviour).

- **Unreliable areas follow their neighbourhood's motion**
  (`interp.confidence`, default 0.5). Each made pixel checks that the motion
  from A to B is the same at both ends of its path; where it isn't (RIFE on a
  blurred whip pan, which tears and cross-hatches edges), the CPU path shows
  the nearer real frame there. With RIFE the pixel instead follows the
  average motion around it (8 flow pixels each way): softer, but still at the
  made frame's moment. Showing the real frame there put patches from another
  moment beside made pixels, so a fast-moving object appeared in two places
  at once (a see-through double). With RIFE the difference counts much less
  where its occlusion mask has already picked one side, so covered and
  uncovered edges keep the mask's result. This makes whole-pair `flow_fail`
  needed only when most of the picture fails. With RIFE, 0 turns it off.

## Smoothing only fast motion

`interp.adapt_seconds` (0 = off, the default) makes smoothness follow the
motion: full `interp.strength` for motion at least as fast as crossing the
screen in that many seconds, none at a quarter of that speed, rising smoothly
in between. Speed is the 90th percentile of the pair's motion, so a large
moving object counts as well as a pan. The look-ahead spreads it over three
pairs each side (an eighth of a second at 24 fps), so smoothing starts just
before a pan and ends just after it, and it never reaches across a cut.

Slow scenes then keep the film's cadence while pans are smoothed. 8 seconds is
a reasonable first try (a pan across the screen in 8 s is clearly juddery at
24 fps); larger values smooth more.

`interp.adapt_whole` (off by default) drops the in-between: every stretch is
either fully smooth or plain film. A part-way strength moves unevenly even
though it makes frames (at half strength, 24 -> 60 steps by 0.2 and 0.7 of a
source frame in turn; full strength always by 0.4), and a shot whose speed is
near the limit spends most of its time there. Each shot is decided at its cut,
from its first four pairs. Within a shot it turns smooth when two pairs in a
row reach the full-smoothness speed, and back to film after 24 pairs in a row
(1 s) below half of it. Pairs whose motion fails its check don't count. Shots
the motion can't follow still turn to film, with their short easing.

## Checking what it did

`{"cmd":"trace","path":"/tmp/trace.jsonl"}` on the control socket writes one
line per output frame: the pair and position (`a`, `b`, `t`), whether it was
made (`synth`), the `strength` used, the share of the motion that failed its
check (`inconsistent`), the motion `speed` in picture widths per second, and
the `fallback` reason when a frame was not made (`scene-cut`, `flow-late`,
`flow-fail`), the pair's `match` (above; null when it can't tell), and
`cut_ignored` on refreshes made across a brightness cut that was only light.
The status counters include `flow_failed` and `cuts_ignored`.

Each pair's motion goes to the GPU ahead of time, while the previous refresh
is on screen, for the pair on screen and up to three after it: at the rate the
source needs plus a quarter, one or two textures per refresh (at 24 -> 60 with
the mask a pair needs 3 textures in 2.5 refreshes, so one per refresh would
fall behind). Only what the synthesis reads is sent: with RIFE's occlusion mask, the
two midpoint motion fields and the one-channel mask (about 10 MB a pair at
960x540, half of what all five textures took); otherwise the forward and
backward motion. `timings_ms.upload` is the upload time per refresh, and the
`uploads_late` counter counts refreshes that had to upload a pair on the spot
because it wasn't ready ahead (sending a whole pair at once used to push a
refresh past its slot about once a second at 960x540).

## Try it offline first

`tools/interp_prototype.py` runs RIFE on your own clips and compares:

- `full` — RIFE at full resolution for every in-between frame (reference);
- `per-t` — RIFE at `--flow-width` per in-between frame, pictures at full resolution;
- `once` — RIFE once per pair at `--flow-width`, straight-line motion for the rest
  (what the engine does).

```sh
pip install torch numpy
git clone https://github.com/hzwer/Practical-RIFE   # add the model to train_log/
python3 tools/interp_prototype.py --rife-dir Practical-RIFE \
    --input film_4k_hdr.mkv --start 1000 --frames 48 --factor 5 --out out/
```

It prints the time per frame and PSNR of the fast methods against `full`, and
writes lossless files plus a side-by-side `compare.mkv` (HDR10 tags kept).
`--selftest` checks the code without a model or video.

## Known limits

- RIFE on TensorRT runs in its own CUDA context, which the GPU time-slices
  with Kestrel's Vulkan context. With NVIDIA's default slices a long
  inference made refreshes late (about 1.5 a second at 960x540 on an RTX
  5070). The service sets short slices at start (`nvidia-smi compute-policy
  --set-timeslice=1`, in `kestreld.service`); `nvidia-smi compute-policy -l`
  shows the current one.

- The CPU estimator struggles with areas that have no detail along the
  direction of motion (aperture problem), visible as small tears at edges.
  RIFE does not have this weakness.
- The TensorRT path currently copies frames through host memory; zero-copy
  Vulkan/CUDA sharing is planned.
