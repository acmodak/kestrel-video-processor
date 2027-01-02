#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# End-to-end smoke tests for kestreld. Runs headless on any Vulkan driver,
# including Mesa's software one (lavapipe), so it works on CI runners with no GPU.
#
#   scripts/ci-smoke.sh [BUILD_DIR]          # default: build
#   scripts/ci-smoke.sh build --update-refs  # rewrite tests/data/ref_*.png after an intended change
#   scripts/ci-smoke.sh build --part 1       # only the first half: films and pictures
#   scripts/ci-smoke.sh build --part 2       # only the second: live inputs, control, AI upscaling, Kodi, audio
#
# Needs: ffmpeg (with libx265 not required: the clip is in tests/data), python3.
# Optional: xvfb-run for the window test, sway + swaybg (+ foot) for the Kodi
# input and key tests (each skipped if missing).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-build}"
[[ "$BUILD" = /* ]] || BUILD="$ROOT/$BUILD"
UPDATE=0 PART=all
case "${2:-}" in
    "") ;;
    --update-refs) UPDATE=1 PART=1 ;;   # all the reference frames are in the first half
    --part) PART="${3:-}"; [[ "$PART" == [12] ]] || { echo "--part is 1 or 2" >&2; exit 2; } ;;
    *) echo "unknown option: $2" >&2; exit 2 ;;
esac

K="$BUILD/kestreld"
DATA="$ROOT/tests/data"
CLIP="$DATA/hdr10_cut.mkv"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
FAILS=0

say()  { printf '\n\033[1;36m== %s\033[0m\n' "$*"; }
pass() { printf '\033[1;32mPASS\033[0m %s\n' "$*"; }
fail() { printf '\033[1;31mFAIL\033[0m %s\n' "$*"; FAILS=$((FAILS + 1)); }

# Small, fast, reproducible output. Contrast recovery is off: on lavapipe,
# libplacebo's contrast recovery is not deterministic (docs/debugging.md).
BASE='"display":{"width":640,"height":360,"output":"sdr_bt709","refresh_hz":119.88},"tonemap":{"contrast_recovery":0},"input":{"loop":false}'
LOOP="${BASE/\"loop\":false/\"loop\":true}"
PB='"display":{"width":640,"height":360,"output":"sdr_bt709"}'

# run NAME ARGS... : runs kestreld, keeps its log, prints the "done:" counters.
run() {
    local name="$1"; shift
    if ! "$K" -c /dev/null --socket '' "$@" >"$WORK/$name.log" 2>&1; then
        fail "$name: kestreld exited with an error"; tail -20 "$WORK/$name.log"; return 1
    fi
    grep -o 'done: .*' "$WORK/$name.log" || { fail "$name: no summary line"; tail -20 "$WORK/$name.log"; return 1; }
}
# counter NAME FIELD : a number from the summary line, e.g. counter interp dropped
counter() { grep -o 'done: .*' "$WORK/$1.log" | grep -o "[0-9]* $2" | grep -o '^[0-9]*'; }

[[ -x "$K" ]] || { echo "no kestreld in $BUILD (build first)" >&2; exit 1; }
"$K" -c /dev/null --print-settings >/dev/null 2>&1 || { echo "kestreld --print-settings failed" >&2; exit 1; }

say "Vulkan device"
command -v vulkaninfo >/dev/null && vulkaninfo --summary 2>/dev/null | grep -E 'deviceName|driverName' | head -4 || true

# The clip's first 30 frames with every third frame much brighter (used in both halves).
make_flash() {
    ffmpeg -loglevel error -y -i "$CLIP" -frames:v 30 \
        -vf "eq=eval=frame:brightness='if(eq(mod(n\\,3)\\,1)\\,0.25\\,0)'" \
        -c:v ffv1 -pix_fmt yuv420p10le -color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc \
        "$WORK/flash.mkv"
}

# The two halves take about as long as each other. Neither may use files,
# results or variables of the other: they run on different machines in CI.
part_1() {
# ---------------------------------------------------------------------------
say "Test pattern (1080p HDR10, built in), 48 frames"
if run pattern -i testpattern -o null -n 48 -s "{$BASE}"; then
    [[ "$(counter pattern presented)" == 48 && "$(counter pattern dropped)" == 0 ]] \
        && pass "48 presented, none dropped" || fail "pattern counters wrong"
fi

# ---------------------------------------------------------------------------
say "HDR10 file, 23.976 -> 119.88 Hz with motion interpolation"
if run interp -i "file:$CLIP" -o null -s "{$BASE,\"interp\":{\"enabled\":true}}"; then
    pres=$(counter interp presented); syn=$(counter interp synthesised)
    drop=$(counter interp dropped); late=$(counter interp "flow late")
    # 60 source frames -> about 300 output frames, 4 of every 5 made by interpolation,
    # less a few around the scene cut and the last frame.
    if (( pres >= 290 && syn * 100 >= pres * 75 && drop == 0 && late == 0 )); then
        pass "$pres presented, $syn synthesised, none dropped or late"
    else
        fail "interp counters: presented=$pres synthesised=$syn dropped=$drop late=$late"
    fi
    # Motion goes to the GPU ahead of time, a texture per refresh: only the
    # first pair (nothing to be ahead of yet) is uploaded on the spot.
    ul=$(counter interp "uploads late")
    (( ul <= 2 )) && pass "motion uploaded ahead ($ul late)" || fail "motion uploaded late $ul times"
    # The clip's cut (colour bars to a fractal) is a real one: never ignored.
    ign=$(counter interp "cuts ignored")
    [[ "$ign" == 0 ]] && pass "the real cut is kept" || fail "real cut ignored ($ign refreshes)"
fi

# ---------------------------------------------------------------------------
say "Motion safeguards: adaptive smoothness and flow failure"
# The clip's motion is about a third of the picture width per second.
# Adaptive, full smoothness only for a screen crossed in 0.5 s: almost nothing made.
if run adapt_fast -i "file:$CLIP" -o null -s "{$BASE,\"interp\":{\"enabled\":true,\"adapt_seconds\":0.5}}"; then
    syn=$(counter adapt_fast synthesised)
    (( syn <= 10 )) && pass "slow motion for this setting: $syn synthesised" || fail "adapt 0.5 s: $syn synthesised"
fi
# ...and for a screen crossed in 20 s: the same as without it.
if run adapt_slow -i "file:$CLIP" -o null -s "{$BASE,\"interp\":{\"enabled\":true,\"adapt_seconds\":20}}"; then
    syn=$(counter adapt_slow synthesised); full=$(counter interp synthesised)
    (( syn == full )) && pass "fast motion for this setting: $syn synthesised, as without it" \
        || fail "adapt 20 s: $syn synthesised, $full without"
fi
# The same two with whole stretches: all film, and all smooth.
if run whole_fast -i "file:$CLIP" -o null -s "{$BASE,\"interp\":{\"enabled\":true,\"adapt_seconds\":0.5,\"adapt_whole\":true}}"; then
    syn=$(counter whole_fast synthesised)
    (( syn == 0 )) && pass "whole stretches, slow for this setting: none synthesised" || fail "adapt 0.5 s whole: $syn synthesised"
fi
if run whole_slow -i "file:$CLIP" -o null -s "{$BASE,\"interp\":{\"enabled\":true,\"adapt_seconds\":20,\"adapt_whole\":true}}"; then
    syn=$(counter whole_slow synthesised); full=$(counter interp synthesised)
    (( syn == full )) && pass "whole stretches, fast for this setting: $syn synthesised, as without it" \
        || fail "adapt 20 s whole: $syn synthesised, $full without"
fi
# Flow failure at 5 % (a strict threshold): the CPU estimate of this clip fails
# it. Since the fade (#63) such pairs are pulled to the real frame before
# synthesis, so they show up as few frames made rather than as "flow failed".
if run flowfail -i "file:$CLIP" -o null -s "{$BASE,\"interp\":{\"enabled\":true,\"flow_fail\":5}}"; then
    ff=$(counter flowfail "flow failed"); syn=$(counter flowfail synthesised); full=$(counter interp synthesised)
    (( syn < 150 && syn < full )) && pass "failed motion shown as real frames: $syn synthesised ($full without), $ff flow failed" \
        || fail "flow_fail 5: $syn synthesised ($full without), $ff flow failed"
fi

# ---------------------------------------------------------------------------
say "Even rhythm at 23.976 -> 59.94 Hz (interp.even_motion, interp.even_film)"
U="${BASE/119.88/59.94}"
if run even_full -i "file:$CLIP" -o "y4m:$WORK/ev1.y4m" -n 60 -s "{$U,\"interp\":{\"enabled\":true}}" &&
   run even_full_off -i "file:$CLIP" -o "y4m:$WORK/ev0.y4m" -n 60 -s "{$U,\"interp\":{\"enabled\":true,\"even_motion\":false}}"; then
    cmp -s "$WORK/ev1.y4m" "$WORK/ev0.y4m" && head -1 "$WORK/ev1.y4m" | grep -q 'F59940:1000' \
        && pass "full smoothness: the same with and without it" || fail "even_motion changed full smoothness, or the output is not 59.94 Hz"
fi
rm -f "$WORK"/ev?.y4m
# At 40 % three of five refreshes are film frames, with the old spacing one.
if run even_low -i "file:$CLIP" -o null -s "{$U,\"interp\":{\"enabled\":true,\"strength\":0.4,\"flow_fail\":100}}" &&
   run even_low_off -i "file:$CLIP" -o null -s "{$U,\"interp\":{\"enabled\":true,\"strength\":0.4,\"flow_fail\":100,\"even_motion\":false}}"; then
    on=$(counter even_low synthesised); off=$(counter even_low_off synthesised)
    (( on > 40 && on < off * 6 / 10 )) && pass "40 %: $on made, $off without it" || fail "40 %: $on made, $off without it"
fi
# Film shown as film: 2 of 5 refreshes are blends; none without the setting.
if run even_film -i "file:$CLIP" -o null -s "{$U,\"interp\":{\"enabled\":true,\"strength\":0,\"even_film\":true}}" &&
   run even_film_off -i "file:$CLIP" -o null -s "{$U,\"interp\":{\"enabled\":true,\"strength\":0}}"; then
    on=$(counter even_film blended); off=$(counter even_film_off blended); mk=$(counter even_film synthesised)
    (( on >= 45 && on <= 60 && off == 0 && mk == 0 )) && pass "film shown evenly: $on blended" || fail "even_film: $on blended ($off without it), $mk made"
fi

# ---------------------------------------------------------------------------
say "Flashes are not cuts (interp.cut_match)"
# The clip's first 30 frames with every third frame much brighter: each flash
# is a brightness cut to the tone tracker, but the picture is the same. Flow
# failure is off so only the cut decision differs (the CPU estimator itself
# fails on such a jump in light; RIFE does not).
make_flash
if run flash_cut -i "file:$WORK/flash.mkv" -o null -s "{$BASE,\"interp\":{\"enabled\":true,\"flow_fail\":100,\"cut_match\":1}}" &&
   run flash -i "file:$WORK/flash.mkv" -o null -s "{$BASE,\"interp\":{\"enabled\":true,\"flow_fail\":100}}"; then
    before=$(counter flash_cut synthesised); after=$(counter flash synthesised); ign=$(counter flash "cuts ignored")
    (( ign >= 40 && after >= before + 40 )) \
        && pass "flashes interpolated: $before -> $after synthesised, $ign refreshes past a light-only cut" \
        || fail "flashes: $before -> $after synthesised, $ign cuts ignored"
fi

# ---------------------------------------------------------------------------
say "Light settings (ARM boards): no motion estimation even with interpolation switched on"
LIGHT=$(python3 -c 'import json,sys; l=json.load(open(sys.argv[1])); l["interp"]["enabled"]=True; print(json.dumps(l)[1:-1])' "$ROOT/config/light.json")
if run light -i "file:$CLIP" -o null -n 120 -s "{$BASE,$LIGHT}"; then
    syn=$(counter light synthesised)
    if [[ "$syn" == 0 ]] && ! grep -q "estimator" "$WORK/light.log"; then
        pass "120 frames, none synthesised, no motion estimator started"
    else
        fail "light settings: $syn synthesised"; grep -i "estimator" "$WORK/light.log" | head -3
    fi
fi

# ---------------------------------------------------------------------------
say "Picture matches the reference frames"
# Output frames: two real, two made by interpolation, two either side of the scene cut.
REF_FRAMES=(0 2 101 179 181 280)
if run refs -i "file:$CLIP" -o "y4m:$WORK/out.y4m" -s "{$BASE,\"interp\":{\"enabled\":true}}"; then
    for n in "${REF_FRAMES[@]}"; do
        ref="$DATA/ref_$n.png"
        if [[ $UPDATE -eq 1 ]]; then
            ffmpeg -loglevel error -y -i "$WORK/out.y4m" -vf "select=eq(n\\,$n)" -frames:v 1 -pix_fmt rgb48be "$ref"
            echo "wrote $ref"; continue
        fi
        [[ -f "$ref" ]] || { fail "missing $ref (run with --update-refs)"; continue; }
        psnr=$(ffmpeg -hide_banner -i "$WORK/out.y4m" -i "$ref" -filter_complex \
            "[0:v]select=eq(n\\,$n),setpts=0,format=rgb48le[a];[1:v]setpts=0,format=rgb48le[b];[a][b]psnr" \
            -f null - 2>&1 | grep -o 'average:[0-9.inf]*' | cut -d: -f2)
        # Bit-identical on the same driver; allow for rounding on other drivers and versions.
        if [[ "$psnr" == inf ]] || python3 -c "import sys; sys.exit(0 if float('$psnr') >= 45 else 1)" 2>/dev/null; then
            pass "frame $n: PSNR $psnr dB"
        else
            fail "frame $n: PSNR ${psnr:-?} dB (want >= 45)"
            mkdir -p "$ROOT/out" && ffmpeg -loglevel error -y -i "$WORK/out.y4m" -vf "select=eq(n\\,$n)" \
                -frames:v 1 -pix_fmt rgb48be "$ROOT/out/got_$n.png" && echo "  saved out/got_$n.png"
        fi
    done
fi

# ---------------------------------------------------------------------------
say "Black stays black, and the steps just above it show"
# Left: film black (code 64). Right: code 84 (0.016 nits). The display's black
# at its default, and at 0 (an OLED), which must not be taken for "not given".
ffmpeg -loglevel error -y -f lavfi -i "color=black:s=640x360:r=24:d=0.5,format=yuv420p10le,geq=lum='if(lt(X,320),64,84)':cb=512:cr=512" \
    -c:v ffv1 -color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc -color_range tv "$WORK/black.mkv"
for c in "sdr_bt709 0.005" "sdr_bt709 0" "hdr10 0.005" "hdr10 0"; do
    read -r out nits <<<"$c"
    if run "black_${out}_$nits" -i "file:$WORK/black.mkv" -o "y4m:$WORK/black.y4m" -n 3 \
        -s "{\"display\":{\"width\":640,\"height\":360,\"output\":\"$out\",\"gamma\":\"2.2\",\"black_nits\":$nits,\"refresh_hz\":24},\"interp\":{\"enabled\":false},\"input\":{\"loop\":false}}"; then
        if msg=$(python3 - "$WORK/black.y4m" "$out" <<'PY'
import sys
import numpy as np
d = open(sys.argv[1], "rb").read()
start = d.index(b"\n") + 1 + 6  # header line, then "FRAME\n"
y = np.frombuffer(d, "<u2", 640 * 360, start).reshape(360, 640)
black, step = y[:, 20:280], y[:, 360:620].mean()
low = 82 if sys.argv[2] == "hdr10" else 72
print(f"black {black.min()}..{black.max()}, step {step:.1f}")
sys.exit(0 if black.min() == black.max() == 64 and low <= step <= 86 else 1)
PY
        ); then pass "$out, display black $nits: $msg"; else fail "$out, display black $nits: $msg (want black 64)"; fi
    fi
done

# ---------------------------------------------------------------------------
say "HLG shows the same light as HDR10"
# Six patches written twice: as HLG, and as the light HLG means on its 1000-nit
# reference display in PQ. Also with the AI upscaler, which has its own path.
python3 - "$WORK" <<'PY'
import sys
import numpy as np
W, H = 320, 180
KR, KB = 0.2627, 0.0593
luma = np.array([KR, 1 - KR - KB, KB])
e = np.zeros((H, W, 3))
for i, c in enumerate([(.75, .75, .75), (.5, .5, .5), (.25, .25, .25), (.1, .1, .1), (.62, .5, .43), (.5, .05, .05)]):
    e[i // 3 * 90:i // 3 * 90 + 90, i % 3 * 107:i % 3 * 107 + 107] = c
a, b, c = .17883277, .28466892, .55991073
scene = np.where(e <= .5, e * e / 3, (np.exp((np.maximum(e, .5) - c) / a) + b) / 12)
nits = 1000 * np.maximum(scene @ luma, 1e-9)[..., None] ** .2 * scene
y = (nits / 10000) ** .1593017578125
pq = ((.8359375 + 18.8515625 * y) / (1 + 18.6875 * y)) ** 78.84375
for name, rgb in ("hlg", e), ("pq", pq):
    Y = rgb @ luma
    planes = 64 + 876 * Y, 512 + 896 * (rgb[..., 2] - Y) / (2 * (1 - KB)), 512 + 896 * (rgb[..., 0] - Y) / (2 * (1 - KR))
    open(f"{sys.argv[1]}/{name}.yuv", "wb").write(b"".join(np.round(p).astype("<u2").tobytes() for p in planes) * 12)
PY
for t in "hlg arib-std-b67" "pq smpte2084"; do
    read -r name trc <<<"$t"
    ffmpeg -loglevel error -y -f rawvideo -pix_fmt yuv444p10le -s 320x180 -r 24 -i "$WORK/$name.yuv" -c:v ffv1 \
        -color_primaries bt2020 -color_trc "$trc" -colorspace bt2020nc -color_range tv "$WORK/$name.mkv"
done
for c in "sdr_bt2020 100 off" "hdr10 1000 off" "sdr_bt2020 100 artcnn_c4f16"; do
    read -r out peak ai <<<"$c"
    ok=1
    for name in hlg pq; do
        run "$name" -i "file:$WORK/$name.mkv" -o "y4m:$WORK/$name.y4m" -n 3 \
            -s "{\"display\":{\"width\":640,\"height\":360,\"output\":\"$out\",\"peak_nits\":$peak,\"refresh_hz\":24},\"scaling\":{\"upscale\":true,\"ai_upscaler\":\"$ai\"},\"input\":{\"loop\":false}}" >/dev/null || ok=0
    done
    (( ok )) || continue
    if [[ "$ai" != off ]] && ! grep -qi "artcnn" "$WORK/hlg.log"; then fail "HLG, $ai: the network did not run"; continue; fi
    if msg=$(python3 - "$WORK/hlg.y4m" "$WORK/pq.y4m" <<'PY'
import sys
import numpy as np
def frame(p):
    d = open(p, "rb").read()
    return np.frombuffer(d[-640 * 360 * 6:], "<u2").reshape(3, 360, 640).astype(float)
a, b = map(frame, sys.argv[1:])
worst = max(abs(a[:, y:y + 60, x:x + 60].mean((1, 2)) - b[:, y:y + 60, x:x + 60].mean((1, 2))).max()
            for y in (60, 240) for x in (70, 290, 510))
print(f"largest difference {worst:.1f} codes")
sys.exit(0 if worst <= 8 and b[0].max() > 300 else 1)
PY
    ); then pass "$out, AI upscaling $ai: $msg"; else fail "$out, AI upscaling $ai: $msg (want 8 or less)"; fi
done

# ---------------------------------------------------------------------------
say "Geometry: keystone, fine grid, curved screen, lens, convergence, pattern"
# The alignment pattern is procedural, so this frame checks the whole warp path
# (map, inverse, edge anti-aliasing, per-channel convergence) bit for bit.
G5='[[[0,0],[0,0],[0,0],[0,0],[0,0]],[[0,0],[0,0],[0,0],[0,0],[0,0]],[[0,0],[0,0],[0.03,0.02],[0,0],[0,0]],[[0,0],[0,0],[0,0],[0,0],[0,0]],[[0,0],[0,0],[0,0],[0,0],[0,0]]]'
GEO="\"geometry\":{\"enabled\":true,\"pattern\":\"points\",\"pattern_focus\":112,\"points\":[[0.04,0.03],[0,0],[-0.04,0.03],[0,0],[0,0],[0,0],[0,0],[0,0]],\"grid_cols\":5,\"grid_rows\":5,\"grid\":$G5,\"curve_smile\":0.01,\"barrel\":0.03,\"lens_center_y\":0.1,\"red_x\":1.5,\"blue_y\":-1}"
for kind in pattern picture; do
    patch="{$BASE,$GEO}"
    [[ $kind == picture ]] && patch="${patch/\"points\",\"pattern_focus\"/\"off\",\"pattern_focus\"}"
    ref="$DATA/ref_geometry_$kind.png"
    if run "geo_$kind" -i "file:$CLIP" -o "y4m:$WORK/geo_$kind.y4m" -n 3 -s "$patch"; then
        if [[ $UPDATE -eq 1 ]]; then
            ffmpeg -loglevel error -y -i "$WORK/geo_$kind.y4m" -vf "select=eq(n\\,2)" -frames:v 1 -pix_fmt rgb48be "$ref"
            echo "wrote $ref"; continue
        fi
        [[ -f "$ref" ]] || { fail "missing $ref (run with --update-refs)"; continue; }
        psnr=$(ffmpeg -hide_banner -i "$WORK/geo_$kind.y4m" -i "$ref" -filter_complex \
            "[0:v]select=eq(n\\,2),setpts=0,format=rgb48le[a];[1:v]setpts=0,format=rgb48le[b];[a][b]psnr" \
            -f null - 2>&1 | grep -o 'average:[0-9.inf]*' | cut -d: -f2)
        if [[ "$psnr" == inf ]] || python3 -c "import sys; sys.exit(0 if float('$psnr') >= 45 else 1)" 2>/dev/null; then
            pass "geometry $kind: PSNR $psnr dB"
        else
            fail "geometry $kind: PSNR ${psnr:-?} dB (want >= 45)"
            mkdir -p "$ROOT/out" && ffmpeg -loglevel error -y -i "$WORK/geo_$kind.y4m" -vf "select=eq(n\\,2)" \
                -frames:v 1 -pix_fmt rgb48be "$ROOT/out/got_geometry_$kind.png" && echo "  saved out/got_geometry_$kind.png"
        fi
    fi
done

# ---------------------------------------------------------------------------
say "Set-up patterns and zone convergence"
# y4m_rgb FILE : the last frame as an RGB array (BT.709 limited range), for the checks below.
cat >"$WORK/y4m.py" <<'PYEOF'
# Plain Python (no numpy on the CI runner): reads one pixel of the last
# frame of a 4:4:4 10-bit y4m as RGB (BT.709, limited range, 0..1).
import struct
class Frame:
    def __init__(self, path):
        d = open(path, "rb").read()
        head = d[:d.index(b"\n")].split()
        self.w = int([h for h in head if h[:1] == b"W"][0][1:]); self.h = int([h for h in head if h[:1] == b"H"][0][1:])
        self.d, self.s = d, d.rindex(b"FRAME\n") + 6
    def code(self, plane, x, y):
        o = self.s + 2 * (plane * self.w * self.h + y * self.w + x)
        return struct.unpack_from("<H", self.d, o)[0]
    def rgb(self, x, y):
        Y, u, v = (self.code(0, x, y) - 64) / 876, (self.code(1, x, y) - 512) / 896, (self.code(2, x, y) - 512) / 896
        return (Y + 1.5748 * v, Y - 0.1873 * u - 0.4681 * v, Y + 1.8556 * u)
PYEOF
if run pat_steps -i patterns:grey_steps -o "y4m:$WORK/steps.y4m" -n 2 -s "{$PB}" &&
   run pat_black -i patterns:black_clipping -o "y4m:$WORK/black.y4m" -n 2 -s "{$PB}"; then
    if python3 - "$WORK" <<'PYEOF'
import sys; sys.path.insert(0, sys.argv[1])
from y4m import Frame
g = Frame(sys.argv[1] + "/steps.y4m")
cols = [g.rgb(int(640 * (i + 0.5) / 21), 100)[1] for i in range(21)]
assert all(b > a for a, b in zip(cols, cols[1:])), ("grey steps not rising", cols)
assert cols[0] < 0.01 and cols[-1] > 0.98, cols
b = Frame(sys.argv[1] + "/black.y4m")
bw = 640 / 15.5
bar = lambda i: b.rgb(int(bw * (1 + 1.5 * i)), 180)[1]
bg = b.rgb(3, 180)[1]
assert abs(bar(0) - bg) < 0.002 and abs(bar(2) - bg) < 0.002, ("below-black bars must vanish", bar(0), bar(2), bg)
assert bar(4) > bg + 0.005, ("bar 72 must show", bar(4), bg)
print("grey steps rise 0..100 %; black clipping bars <= 64 vanish, 72 shows")
PYEOF
    then pass "set-up patterns"; else fail "set-up patterns"; fi
fi

say "Colours the display can show leave unchanged"
# Flat bars of strong colours. An SDR film is BT.709 on a BT.709 display; the
# HDR clip (tests/data; 90 nits, so nothing to tone map) is P3 by its mastering metadata,
# on a P3 display. Both are stored as BT.2020 on the way, which must not make
# the gamut mapping pull them in. Compared in light: 1 = the display's white.
cat >"$WORK/bars.py" <<'PYEOF'
import subprocess, sys
sys.path.insert(0, sys.argv[1])
BARS = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 0), (0, 1, 1), (1, 0, 1), (.6, .05, .05), (.8, .6, .5), (.5, .5, .5)]
if sys.argv[2] == "make":
    planes = [[], [], []]
    for x in range(640):
        r, g, b = BARS[min(x // 71, 8)]
        y = .2126 * r + .7152 * g + .0722 * b
        for p, v in zip(planes, (64 + 876 * y, 512 + 896 * (b - y) / 1.8556, 512 + 896 * (r - y) / 1.5748)):
            p.append(round(v))
    raw = b"".join(b"".join(v.to_bytes(2, "little") for v in p) * 360 for p in planes)
    subprocess.run("ffmpeg -loglevel error -y -f rawvideo -pix_fmt yuv444p10le -s 640x360 -r 24 -i - -c:v ffv1 "
                   "-color_primaries bt709 -color_trc bt709 -colorspace bt709 -color_range tv".split()
                   + [sys.argv[1] + "/bars.mkv"], input=raw * 4, check=True)
    sys.exit()
from y4m import Frame
f, worst = Frame(sys.argv[3]), 0
hdr = sys.argv[2] == "hdr"
P3 = ((.753833, .198597, .04757), (.045744, .941777, .012479), (-.00121, .017602, .983609))  # to BT.2020
for i, c in enumerate(BARS[:8] if hdr else BARS):
    x = 40 + (80 if hdr else 71) * i
    got, want = f.rgb(x, 90), [v ** 2.4 for v in c]
    if hdr:
        Y, u, v = (f.code(0, x, 90) - 64) / 876, (f.code(1, x, 90) - 512) / 896, (f.code(2, x, 90) - 512) / 896
        got = (Y + 1.4746 * v, Y - .16455 * u - .57135 * v, Y + 1.8814 * u)
        want = [max(.9 * sum(m * w for m, w in zip(row, want)), 0) for row in P3]
    worst = max([worst] + [abs(max(g, 0) ** 2.4 - w) for g, w in zip(got, want)])
print(f"largest error {100 * worst:.2f} % of white")
sys.exit(0 if worst < .02 else 1)
PYEOF
python3 "$WORK/bars.py" "$WORK" make
CB='"gamma":"2.4","black_nits":0,"width":640,"height":360,"refresh_hz":24'
for kind in sdr hdr; do
    if [[ $kind == sdr ]]; then
        in="$WORK/bars.mkv"; disp="\"output\":\"sdr_bt709\",\"primaries\":\"bt709\""
    else
        in="$DATA/hdr10_p3_bars.mkv"; disp="\"output\":\"sdr_bt2020\",\"primaries\":\"p3\""
    fi
    if run "bars_$kind" -i "file:$in" -o "y4m:$WORK/bars.y4m" -n 3 \
        -s "{\"display\":{$CB,$disp},\"tonemap\":{\"scene_target\":0,\"knee\":1},\"aspect\":{\"auto_detect\":false},\"input\":{\"loop\":false}}"; then
        if msg=$(python3 "$WORK/bars.py" "$WORK" "$kind" "$WORK/bars.y4m"); then pass "$kind: $msg"; else fail "$kind: $msg"; fi
    fi
done

# The lower half of that clip: greys of 0 to 20 nits, in a film whose metadata
# puts black at 0.005 nits, as most discs do. Sent as HDR10 they keep their codes.
if run bars_shadows -i "file:$DATA/hdr10_p3_bars.mkv" -o "y4m:$WORK/bars.y4m" -n 3 \
    -s "{\"display\":{\"width\":640,\"height\":360,\"refresh_hz\":24,\"output\":\"hdr10\",\"peak_nits\":1000},\"tonemap\":{\"scene_target\":0},\"aspect\":{\"auto_detect\":false},\"input\":{\"loop\":false}}"; then
    if msg=$(python3 - "$WORK" <<'PYEOF'
import sys; sys.path.insert(0, sys.argv[1])
from y4m import Frame
f = Frame(sys.argv[1] + "/bars.y4m")
got = [f.code(0, 40 + 80 * i, 270) for i in range(8)]
print("codes", got)
sys.exit(0 if all(abs(g - w) <= 1 for g, w in zip(got, (64, 77, 83, 104, 119, 195, 281, 377))) else 1)
PYEOF
    ); then pass "dark greys: $msg"; else fail "dark greys: $msg"; fi
fi

# The look controls must also work on a picture shown pixel for pixel with
# debanding off (libplacebo used to drop them there).
for sat in 0 -1; do
    run "bars_look$sat" -i "file:$WORK/bars.mkv" -o "y4m:$WORK/bars_look$sat.y4m" -n 3 \
        -s "{\"display\":{$CB,\"output\":\"sdr_bt709\"},\"scaling\":{\"deband\":false},\"look\":{\"saturation\":$sat},\"input\":{\"loop\":false}}" >/dev/null || true
done
if python3 - "$WORK" <<'PYEOF'
import sys; sys.path.insert(0, sys.argv[1])
from y4m import Frame
a, b = (Frame(f"{sys.argv[1]}/bars_look{s}.y4m").rgb(40, 180) for s in (0, -1))
sys.exit(0 if max(b) - min(b) < 0.8 * (max(a) - min(a)) else 1)
PYEOF
then pass "look controls with debanding off"; else fail "look controls do nothing with debanding off"; fi

# ---------------------------------------------------------------------------
say "Look controls"
# All at zero must be bit-identical to not setting them; contrast and shadow
# detail keep black and white; saturation scales colour around grey.
ZERO='"look":{"shadows":0,"contrast":0,"saturation":0,"highlight_desat":0,"gamut_compress":0.8}'
if run look_zero -i patterns:grey_steps -o "y4m:$WORK/look_zero.y4m" -n 2 -s "{$PB,$ZERO}" >/dev/null &&
   run look_con -i patterns:grey_steps -o "y4m:$WORK/look_con.y4m" -n 2 -s "{$PB,\"look\":{\"contrast\":0.5}}" >/dev/null &&
   run look_sh -i patterns:grey_steps -o "y4m:$WORK/look_sh.y4m" -n 2 -s "{$PB,\"look\":{\"shadows\":0.5}}" >/dev/null &&
   run look_bars -i patterns:colour_bars -o "y4m:$WORK/look_bars.y4m" -n 2 -s "{$PB}" >/dev/null &&
   run look_sat -i patterns:colour_bars -o "y4m:$WORK/look_sat.y4m" -n 2 -s "{$PB,\"look\":{\"saturation\":-1}}" >/dev/null; then
    if cmp -s "$WORK/steps.y4m" "$WORK/look_zero.y4m" && python3 - "$WORK" <<'PYEOF'
import sys; sys.path.insert(0, sys.argv[1])
from y4m import Frame
col = lambda f, i: f.rgb(int(640 * (i + 0.5) / 21), 100)[1]
d, c, s = (Frame(sys.argv[1] + n) for n in ("/steps.y4m", "/look_con.y4m", "/look_sh.y4m"))
for f in (c, s):
    v = [col(f, i) for i in range(21)]
    assert all(b > a for a, b in zip(v, v[1:])), ("steps must keep rising", v)
    assert abs(v[0] - col(d, 0)) < 0.003 and abs(v[-1] - col(d, 20)) < 0.003, ("black/white moved", v)
assert col(c, 2) < col(d, 2) - 0.02 and col(c, 18) > col(d, 18) + 0.02, "contrast: darks down, brights up"
assert col(s, 2) > col(d, 2) + 0.02 and abs(col(s, 18) - col(d, 18)) < 0.003, "shadow detail lifts darks only"
b, g = Frame(sys.argv[1] + "/look_bars.y4m"), Frame(sys.argv[1] + "/look_sat.y4m")
spread = lambda p: max(p) - min(p)
x = int(640 * 6.5 / 8)  # red bar
assert spread(g.rgb(x, 100)) < 0.7 * spread(b.rgb(x, 100)), ("saturation -1 must reduce colour", b.rgb(x, 100), g.rgb(x, 100))
print("zero = bit-identical; contrast / shadow detail keep black and white; saturation reduces colour")
PYEOF
    then pass "look controls"; else fail "look controls"; fi
fi

# Red moved 2 px right at the centre zone point only: the centre line splits
# there, and the edge of the screen (another zone point) stays converged.
CONV='"geometry":{"enabled":true,"conv_cols":3,"conv_rows":3,"conv":[[[0,0,0,0],[0,0,0,0],[0,0,0,0]],[[0,0,0,0],[2,0,0,0],[0,0,0,0]],[[0,0,0,0],[0,0,0,0],[0,0,0,0]]]}'
if run conv -i patterns:framing -o "y4m:$WORK/conv.y4m" -n 2 -s "{$PB,$CONV}"; then
    if python3 - "$WORK" <<'PYEOF'
import sys; sys.path.insert(0, sys.argv[1])
from y4m import Frame
f = Frame(sys.argv[1] + "/conv.y4m")
def centroid(row, ch, x0, x1):
    v = [max(f.rgb(x, row)[ch], 0.0) for x in range(x0, x1)]
    return sum(a * x for a, x in zip(v, range(x0, x1))) / sum(v)
d_mid = centroid(170, 0, 300, 340) - centroid(170, 1, 300, 340)   # centre line near the centre point
d_edge = centroid(5, 0, 300, 340) - centroid(5, 1, 300, 340)      # centre line at the top edge
assert 1.4 < d_mid < 2.4, ("red not shifted at the centre", d_mid)
assert abs(d_edge) < 0.3, ("red shifted at the top edge", d_edge)
print(f"red shift: {d_mid:.2f} px at the centre zone, {d_edge:.2f} px at the top edge")
PYEOF
    then pass "zone convergence"; else fail "zone convergence"; fi
fi

# ---------------------------------------------------------------------------
say "Subtitles: embedded text track, sidecar file, language choice"
# Fonts differ between machines, so this compares a frame with and without
# subtitles instead of against a stored picture: the top half must be the
# same (bar rounding: subtitles route the frame through the compositing pass),
# the bottom must change.
printf '1\n00:00:00,000 --> 00:00:09,000\nKestrel subtitle check\n\n' > "$WORK/en.srt"
if ffmpeg -loglevel error -y -i "$CLIP" -i "$WORK/en.srt" -map 0:v -map 1 -c:v copy -c:s srt \
        -metadata:s:s:0 language=eng "$WORK/subs.mkv"; then
    cp "$WORK/en.srt" "$WORK/subs.de.srt"
    for kind in off on side; do
        case $kind in
            off)  S='"subtitles":{"mode":"off"}' ;;
            on)   S='"subtitles":{"mode":"on","languages":"en"}' ;;
            side) S='"subtitles":{"mode":"on","languages":"de"}' ;;
        esac
        run "subs_$kind" -i "file:$WORK/subs.mkv" -o "y4m:$WORK/subs_$kind.y4m" -n 3 -s "{$BASE,$S}" >/dev/null
    done
    grep -q "subtitles: eng (subrip)" "$WORK/subs_on.log" && pass "English track chosen" || fail "English track not chosen"
    grep -q "subtitles: deu (srt, file)" "$WORK/subs_side.log" && pass "sidecar file Film.de.srt chosen" || fail "sidecar not chosen"
    region_psnr() { # file-a file-b crop
        ffmpeg -hide_banner -i "$1" -i "$2" -filter_complex \
            "[0:v]select=eq(n\\,2),setpts=0,crop=$3[a];[1:v]select=eq(n\\,2),setpts=0,crop=$3[b];[a][b]psnr" \
            -f null - 2>&1 | grep -o 'average:[0-9.inf]*' | cut -d: -f2
    }
    top=$(region_psnr "$WORK/subs_off.y4m" "$WORK/subs_on.y4m" "iw:ih/2:0:0")
    bottom=$(region_psnr "$WORK/subs_off.y4m" "$WORK/subs_on.y4m" "iw:ih/4:0:ih*3/4")
    if python3 -c "import sys; t='$top'; sys.exit(0 if (t == 'inf' or float(t) >= 50) and float('$bottom') < 35 else 1)" 2>/dev/null; then
        pass "subtitles drawn at the bottom only (top $top dB, bottom $bottom dB vs no subtitles)"
    else
        fail "subtitle region check: top ${top:-?} dB (want >= 50), bottom ${bottom:-?} dB (want < 35)"
    fi
else
    fail "could not build the subtitle test file"
fi

# ---------------------------------------------------------------------------
say "Calibration: network pattern generator (Resolve protocol), LUT on patches"
# A fake calibration program sends a full-red 10-bit patch in a centred window.
# The 10-bit Y'CbCr written must be exactly BT.709 red (Y 250, Cb 409, Cr 960)
# inside and black outside; through a LUT that halves everything, half red.
yuv_at() { # file x y -> "Y Cb Cr" of the last frame
    python3 - "$1" "$2" "$3" <<'PY'
import struct, sys
d = open(sys.argv[1], "rb").read(); hdr = d[:d.index(b"\n")].split()
w, h = int(hdr[1][1:]), int(hdr[2][1:]); fsz = 6 + w * h * 6
p = len(d) - fsz + 6; x, y = int(sys.argv[2]), int(sys.argv[3])
print(*[struct.unpack("<H", d[p + pl * w * h * 2 + (y * w + x) * 2:][:2])[0] for pl in range(3)])
PY
}
python3 - "$WORK/half.cube" <<'PY'
import sys
n = 5; L = [f"LUT_3D_SIZE {n}"]
for b in range(n):
    for g in range(n):
        for r in range(n):
            L.append(f"{0.5*r/(n-1):.6f} {0.5*g/(n-1):.6f} {0.5*b/(n-1):.6f}")
open(sys.argv[1], "w").write("\n".join(L) + "\n")
PY
GPORT=20871
for lut in false true; do
    python3 "$ROOT/tests/tools/fake_resolve_server.py" $GPORT 1023 0 0 10 0.25 0.25 0.5 0.5 --hold 20 &
    FAKE=$!
    sleep 0.5
    run "gen_$lut" -i testpattern -o "y4m:$WORK/gen_$lut.y4m" -n 2 -s "{$BASE,\"calibration\":{\"enabled\":true,\"lut3d_path\":\"$WORK/half.cube\",\"lut_on_patterns\":$lut,\"generator\":\"resolve\",\"generator_host\":\"127.0.0.1\",\"generator_port\":$GPORT}}" >/dev/null
    kill "$FAKE" 2>/dev/null || true
    wait "$FAKE" 2>/dev/null || true
    GPORT=$((GPORT + 1))
    inside=$(yuv_at "$WORK/gen_$lut.y4m" 320 180)
    outside=$(yuv_at "$WORK/gen_$lut.y4m" 10 10)
    want=$([[ $lut == false ]] && echo "250 409 960" || echo "157 461 736")
    if [[ "$inside" == "$want" && "$outside" == "64 512 512" ]]; then
        pass "patch exact (LUT on patches: $lut): $inside, background $outside"
    else
        fail "patch (LUT on patches: $lut): got $inside / $outside, want $want / 64 512 512"
    fi
done

# ---------------------------------------------------------------------------
say "Training tools: PyTorch copy of the frame synthesis matches the engine"
# Training scores models through tools/train/kestrel_synth.py, so it must stay
# in step with src/gpu/synth.cpp. Needs PyTorch; skipped where it is missing.
if python3 -c "import torch" 2>/dev/null; then
    ffmpeg -loglevel error -y -f lavfi -i "testsrc2=s=640x360:r=24000/1001:d=4,scroll=h=0.02" \
        -c:v libx264 -crf 12 -pix_fmt yuv420p "$WORK/scroll.mkv"
    run synthset -i "file:$WORK/scroll.mkv" -o null -n 70 --tap "synthset:$WORK/ss@62" \
        -s "{$BASE,\"interp\":{\"enabled\":true,\"flow_width\":640}}" >/dev/null
    if out=$(python3 "$ROOT/tools/train/check_synth.py" "$WORK/ss" 2>&1); then
        pass "synthesis copy matches the engine: ${out%%$'\n'*}"
    else
        fail "synthesis copy differs from the engine: $out"
    fi
else
    echo "skipped (no PyTorch)"
fi

# ---------------------------------------------------------------------------
say "Motion plugin: kestreld loads a RIFE-style plugin and uses its motion"
# The RIFE/TensorRT plugin needs NVIDIA's libraries, so a stand-in with the same
# entry points (tests/fake_flow_plugin.cpp) is installed under the real name.
if [[ -f "$BUILD/libkestrel-fake-flow.so" ]]; then
    mkdir -p "$WORK/plugins"
    cp "$BUILD/libkestrel-fake-flow.so" "$WORK/plugins/libkestrel-rife-trt.so"
    if KESTREL_PLUGIN_DIR="$WORK/plugins" run plugin -i "file:$CLIP" -o null -n 40 \
            -s "{$BASE,\"interp\":{\"enabled\":true,\"flow_backend\":\"tensorrt\",\"model_path\":\"good.model\"}}" >/dev/null; then
        if grep -q "motion estimator: fake-plugin" "$WORK/plugin.log" && grep -q "loaded model good.model" "$WORK/plugin.log" \
                && (( $(counter plugin synthesised) > 0 )); then
            pass "plugin loaded, logged through kestreld, $(counter plugin synthesised) frames synthesised from its motion"
        else
            fail "plugin not used"; grep -i "flow\|plugin" "$WORK/plugin.log" | head -5
        fi
    fi
    # With RIFE-style midpoint motion and an occlusion mask (mask.model): the
    # engine's masked synthesis must match a NumPy copy of the same maths.
    if ! python3 -c "import numpy" 2>/dev/null; then
        echo "occlusion mask check skipped (no NumPy: apt install python3-numpy)"
    elif KESTREL_PLUGIN_DIR="$WORK/plugins" run plugin_mask -i "file:$CLIP" -o null -n 40 \
            --tap "synthset:$WORK/mask_ss@21" \
            -s "{$BASE,\"interp\":{\"enabled\":true,\"target_hz\":120,\"flow_backend\":\"tensorrt\",\"model_path\":\"mask.model\"}}" >/dev/null; then
        # The fake motion's bottom quarter flips direction every few columns:
        # the per-pixel fallback must act there, and match NumPy too.
        if python3 "$ROOT/tests/tools/check_mask_synth.py" --expect-fallback "$WORK/mask_ss" > "$WORK/mask_ss.txt" 2>&1; then
            pass "occlusion mask: $(head -1 "$WORK/mask_ss.txt")"
        else
            fail "occlusion mask synthesis"; cat "$WORK/mask_ss.txt"
        fi
        # Midpoint motion and mask (3 textures, fwd/bwd not sent) also go ahead.
        ul=$(counter plugin_mask "uploads late")
        (( ul <= 2 )) && pass "midpoint motion uploaded ahead ($ul late)" || fail "midpoint motion uploaded late $ul times"
    fi
else
    echo "skipped (built without tests)"
fi

# ---------------------------------------------------------------------------
say "RIFE on ncnn (Vulkan): plugin, model loading, motion, auto choice"
# The plugin for GPUs TensorRT does not support (GTX 10xx). A tiny model with
# the same inputs and outputs as a RIFE export reports a constant motion of
# (+2, -1) px (tests/tools/make_ncnn_flow_model.py); it runs on lavapipe here.
if [[ -f "$BUILD/libkestrel-rife-ncnn.so" ]]; then
    python3 "$ROOT/tests/tools/make_ncnn_flow_model.py" "$WORK/const" >/dev/null
    if run ncnn -i "file:$CLIP" -o null -n 40 --tap "flow:$WORK/ncnn_flow.pfm@20" \
            -s "{$BASE,\"interp\":{\"enabled\":true,\"flow_backend\":\"auto\",\"ncnn_model_path\":\"$WORK/const.ncnn.param\"}}" >/dev/null; then
        motion=$(python3 - "$WORK/ncnn_flow.pfm" <<'PY'
import struct, sys
f = open(sys.argv[1], "rb"); f.readline(); w, h = map(int, f.readline().split()); s = float(f.readline())
v = struct.unpack(("<" if s < 0 else ">") + "%df" % (w * h * 3), f.read())
print("%.3f %.3f" % (sum(v[0::3]) / (w * h), sum(v[1::3]) / (w * h)))
PY
)
        grep -q "motion estimator: rife-ncnn" "$WORK/ncnn.log" && [[ "$motion" == "2.000 -1.000" ]] \
            && (( $(counter ncnn synthesised) >= 30 )) \
            && pass "auto chose ncnn, motion $motion px, $(counter ncnn synthesised) synthesised" \
            || { fail "ncnn plugin: motion '$motion'"; grep -E "ncnn|flow" "$WORK/ncnn.log" | head -5; }
    fi
    # RIFE's occlusion mask (out1) comes through: logged, and the engine's
    # masked synthesis matches the NumPy copy. An old export without it is explained.
    if ! python3 -c "import numpy" 2>/dev/null; then
        echo "ncnn occlusion mask check skipped (no NumPy: apt install python3-numpy)"
    elif run ncnn_mask -i "file:$CLIP" -o null -n 40 --tap "synthset:$WORK/ncnn_ss@21" \
            -s "{$BASE,\"interp\":{\"enabled\":true,\"target_hz\":120,\"flow_backend\":\"ncnn\",\"ncnn_model_path\":\"$WORK/const.ncnn.param\"}}" >/dev/null; then
        if grep -q "with its occlusion mask" "$WORK/ncnn_mask.log" \
                && python3 "$ROOT/tests/tools/check_mask_synth.py" "$WORK/ncnn_ss" > "$WORK/ncnn_ss.txt" 2>&1; then
            pass "ncnn occlusion mask: $(head -1 "$WORK/ncnn_ss.txt")"
        else
            fail "ncnn occlusion mask"; grep -E "ncnn|flow" "$WORK/ncnn_mask.log" | head -5; cat "$WORK/ncnn_ss.txt" 2>/dev/null
        fi
    fi
    python3 "$ROOT/tests/tools/make_ncnn_flow_model.py" "$WORK/nomask" --no-mask >/dev/null
    if run ncnn_nomask -i "file:$CLIP" -o null -n 12 \
            -s "{$BASE,\"interp\":{\"enabled\":true,\"flow_backend\":\"ncnn\",\"ncnn_model_path\":\"$WORK/nomask.ncnn.param\"}}" >/dev/null; then
        grep -q "no mask output" "$WORK/ncnn_nomask.log" && grep -q "motion estimator: rife-ncnn" "$WORK/ncnn_nomask.log" \
            && pass "old export without a mask: still used, explained" || fail "ncnn old export"
    fi
    # A missing model is explained, and motion falls back to the CPU estimator.
    if run ncnn_size -i "file:$CLIP" -o null -n 8 \
            -s "{$BASE,\"interp\":{\"enabled\":true,\"flow_backend\":\"ncnn\",\"ncnn_model_path\":\"$WORK/none.ncnn.param\"}}" >/dev/null; then
        grep -q "cannot read model" "$WORK/ncnn_size.log" && grep -q "motion estimator: cpu-lk" "$WORK/ncnn_size.log" \
            && pass "missing model explained, CPU estimator used" || fail "ncnn missing-model message"
    fi
else
    echo "skipped (built without -DKESTREL_WITH_NCNN=ON)"
fi

# ---------------------------------------------------------------------------
say "Real-time pacing (null-paced, wall clock) - report only"
# A software GPU cannot keep up in real time, so this only shows the counters;
# judge pacing on real hardware (docs/debugging.md). It must not hang or crash.
if timeout 60 "$K" -c /dev/null --socket '' -i "file:$CLIP" -o null-paced -n 120 \
        -s "{$LOOP,\"interp\":{\"enabled\":true}}" >"$WORK/paced.log" 2>&1; then
    echo "$(grep -o 'done: .*' "$WORK/paced.log")"
    pass "paced run finished"
else
    fail "paced run hung or crashed"; tail -10 "$WORK/paced.log"
fi

}

part_2() {
# ---------------------------------------------------------------------------
say "Capture signal loss (simulated live input)"
# A live input with no frames from 1.5 to 4.5 s: black and "no signal" after
# the grace time, then the picture again. And an input with no signal at all
# must not block the engine: another input can be chosen while it waits.
SMALL='"display":{"width":320,"height":180},"input":{"signal_grace_s":1}'
if timeout 60 "$K" -c /dev/null --socket '' -i testcapture:1.5-4.5 -o null-paced -n 150 -s "{$SMALL}" \
        >"$WORK/gap.log" 2>&1 &&
   grep -q "no signal for" "$WORK/gap.log" && grep -q "signal back" "$WORK/gap.log"; then
    pass "signal lost, black screen, signal back"
else
    fail "capture gap"; grep -v "parse error" "$WORK/gap.log" | tail -8
fi
GSOCK="$WORK/g.sock"
"$K" -c /dev/null --socket "$GSOCK" -i testcapture:0-1000 -o null-paced -s "{$SMALL}" >"$WORK/nosig.log" 2>&1 &
GPID=$!
for _ in $(seq 50); do [[ -S "$GSOCK" ]] && break; sleep 0.1; done
if timeout 30 python3 - "$GSOCK" <<'PYEOF'
import json, socket, sys, time
def ask(req):
    s = socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect(sys.argv[1])
    f = s.makefile("rw"); f.write(json.dumps(req) + "\n"); f.flush()
    return json.loads(f.readline())
for _ in range(60):
    st = ask({"cmd": "status"})["status"]
    if st["source"]["signal"] == "none":
        break
    time.sleep(0.1)
else:
    raise AssertionError(("no-signal not reported", st["source"]))
assert ask({"cmd": "inputs"})["ok"]
cap = st["capture"]  # the card's figures: no frame yet, so nothing lost either
assert cap["card"] == "test capture" and cap["frames"] == 0 and cap["losses"] == 0 and cap["fps_in"] is None, cap
ask({"cmd": "set_settings", "patch": {"input": {"source": "testpattern"}}})
for _ in range(100):
    st = ask({"cmd": "status"})["status"]
    if st["source"]["description"] == "test pattern" and st["counters"]["presented"] > 0:
        assert st["capture"] is None, st["capture"]
        assert not st["delay"] or st["delay"]["from"] == "film", st["delay"]
        break
    time.sleep(0.1)
else:
    raise AssertionError(("engine stuck on the input without signal", st["source"], st["counters"]))
print("no signal reported; switched to another input while waiting")
PYEOF
then pass "no-signal input does not block the engine"; else fail "no-signal input"; grep -v "parse error" "$WORK/nosig.log" | tail -5; fi
kill "$GPID" 2>/dev/null; wait "$GPID" 2>/dev/null || true

say "Game mode on and off on a live input, same display rate"
# The delay follows (the newest frame in game mode, the look-ahead and two more
# without), or Motion never has a next frame to make in-between frames towards.
"$K" -c /dev/null --socket "$GSOCK" -i testcapture -o null-paced \
    -s '{"display":{"width":160,"height":90,"refresh_hz":47.952},"scaling":{"upscale":false,"upscaler":"bilinear"},"input":{"game_mode":"on"},"interp":{"enabled":true,"mode":"blend","target_hz":47.952}}' >"$WORK/gmode.log" 2>&1 &
GPID=$!
for _ in $(seq 50); do [[ -S "$GSOCK" ]] && break; sleep 0.1; done
if timeout 60 python3 - "$GSOCK" <<'PYEOF'
import json, socket, sys, time
def ask(req):
    s = socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect(sys.argv[1])
    f = s.makefile("rw"); f.write(json.dumps(req) + "\n"); f.flush()
    return json.loads(f.readline())
def wait(what, ok):
    for _ in range(150):
        st = ask({"cmd": "status"})["status"]
        if ok(st):
            return st
        time.sleep(0.1)
    raise AssertionError((what, st["game_mode"], st["clock"], st["counters"], st["output"]))
frame = 1001 / 24000
delay = lambda n: lambda st: abs(st["clock"]["latency"] - n * frame) < 0.005
quick = lambda st: abs(st["clock"]["latency"] - (frame / 2 + 0.003)) < 0.001  # game mode: the newest frame
def measured(what, ok):
    # Source to display: the parts add up, and none is negative.
    d = wait(what, lambda s: s["delay"] and ok(s["delay"]["total_ms"]))["delay"]
    assert abs(sum(p["ms"] for p in d["parts"]) - d["total_ms"]) < 0.01, d
    assert d["from"] == "card" and len(d["parts"]) == 7, d
    assert min(p["ms"] for p in d["parts"]) >= 0 and d["worst_ms"] >= d["total_ms"] - 0.01, d
    print(what, "%.0f ms:" % d["total_ms"], ", ".join("%s %.1f" % (p["id"], p["ms"]) for p in d["parts"]))
    return d["total_ms"]
hz = wait("game mode: the newest frame", quick)["output"]["refresh"]
measured("measured delay, game mode", lambda ms: ms > 0)
ask({"cmd": "set_settings", "patch": {"input": {"game_mode": "auto"}}})
st = wait("game mode off: look-ahead", delay(10))
assert st["output"]["refresh"] == hz, (hz, st["output"])
made = st["counters"]["synthesized"]
wait("in-between frames made", lambda s: s["counters"]["synthesized"] > made + 5)
# Ten frames of look-ahead are 417 ms.
measured("measured delay, look-ahead", lambda ms: ms > 400)
ask({"cmd": "set_settings", "patch": {"input": {"game_mode": "on"}}})
wait("game mode on again", quick)
# The frames held for the look-ahead are let go (they stayed, and with them the
# delay), and the picture goes on (a live clock waiting for a new frame froze it).
last = measured("measured delay, game mode again", lambda ms: ms < 350)
assert last < 350
n = ask({"cmd": "status"})["status"]["counters"]["ingested"]
wait("frames still taken in", lambda s: s["counters"]["ingested"] > n + 24)
# Nothing uses the look-ahead (no tone mapping, no Motion): skipped, unless told not to.
ask({"cmd": "set_settings", "patch": {"input": {"game_mode": "off"}, "interp": {"enabled": False}}})
st = wait("HDR without Motion: the curve uses it", delay(10))
assert not st["lookahead_skipped"] and st["timings_ms"]["flow"] == 0, st["timings_ms"]
ask({"cmd": "set_settings", "patch": {"tonemap": {"enabled": False}}})
assert wait("skipped", delay(2))["lookahead_skipped"]
ask({"cmd": "set_settings", "patch": {"tonemap": {"lookahead_auto": False}}})
assert not wait("kept when asked to", delay(10))["lookahead_skipped"]
ask({"cmd": "set_settings", "patch": {"tonemap": {"lookahead_auto": True}}})
wait("skipped again", delay(2))
ask({"cmd": "set_settings", "patch": {"interp": {"enabled": True}}})
wait("Motion uses it", delay(10))
n = ask({"cmd": "status"})["status"]["counters"]["ingested"]
wait("still going", lambda s: s["counters"]["ingested"] > n + 24)
print("game mode -> 10 frames -> game mode at an unchanged %.3f Hz, frames made" % hz)
PYEOF
then pass "delay follows game mode, and is measured"; else fail "delay follows game mode"; tail -5 "$WORK/gmode.log"; fi
kill "$GPID" 2>/dev/null; wait "$GPID" 2>/dev/null || true

say "A live input opened while paused plays"
# The pause of a film stayed on, and the live input showed only its first picture.
"$K" -c /dev/null --socket "$GSOCK" -i testpattern -o null-paced -s "{$SMALL}" >"$WORK/livepause.log" 2>&1 &
GPID=$!
for _ in $(seq 50); do [[ -S "$GSOCK" ]] && break; sleep 0.1; done
if timeout 60 python3 - "$GSOCK" <<'PYEOF'
import json, socket, sys, time
def ask(req):
    s = socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect(sys.argv[1])
    f = s.makefile("rw"); f.write(json.dumps(req) + "\n"); f.flush()
    return json.loads(f.readline())
status = lambda: ask({"cmd": "status"})["status"]
def taken(s=1.0):  # frames taken in meanwhile
    n = status()["counters"]["ingested"]; time.sleep(s)
    return status()["counters"]["ingested"] - n
def wait(what, ok):
    for _ in range(100):
        if ok(): return
        time.sleep(0.1)
    raise AssertionError((what, status()))
wait("pattern plays", lambda: status()["counters"]["presented"] > 5)
ask({"cmd": "pause", "on": True})
wait("paused", lambda: status()["frozen"])
ask({"cmd": "set_settings", "patch": {"input": {"source": "testcapture"}}})
wait("live input plays", lambda: not status()["frozen"] and taken(0.5) > 5)
ask({"cmd": "pause", "on": True})   # pausing it on purpose still works
wait("live input paused", lambda: status()["frozen"] and taken(0.5) == 0)
ask({"cmd": "pause", "on": False})
wait("live input plays again", lambda: taken(0.5) > 5)
PYEOF
then pass "a paused film does not hold the live input after it"; else fail "live input opened while paused"; tail -5 "$WORK/livepause.log"; fi
kill "$GPID" 2>/dev/null; wait "$GPID" 2>/dev/null || true

# ---------------------------------------------------------------------------
say "Control socket"
SOCK="$WORK/k.sock"
"$K" -c /dev/null --socket "$SOCK" -i "file:$CLIP" -o null-paced -s "{$LOOP}" >"$WORK/sock.log" 2>&1 &
KPID=$!
for _ in $(seq 50); do [[ -S "$SOCK" ]] && break; sleep 0.1; done
if python3 - "$SOCK" <<'EOF'
import json, socket, sys
s = socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect(sys.argv[1])
f = s.makefile("rw")
def ask(req):
    f.write(json.dumps(req) + "\n"); f.flush()
    return json.loads(f.readline())
st = ask({"cmd": "status"})
assert st.get("ok") and "counters" in st["status"], st
import time
for _ in range(100):  # a film: the steps from the decoded frame on, adding up
    d = ask({"cmd": "status"})["status"]["delay"]
    if d: break
    time.sleep(0.1)
assert d and d["from"] == "film" and [p["id"] for p in d["parts"]] == ["intake", "hold", "draw", "queue"], d
assert abs(sum(p["ms"] for p in d["parts"]) - d["total_ms"]) < 0.01 and min(p["ms"] for p in d["parts"]) >= 0, d
print("film delay %.0f ms" % d["total_ms"])
s = ask({"cmd": "get_settings"})
assert s.get("ok") and "tonemap" in s["settings"], s
r = ask({"cmd": "set_settings", "patch": {"tonemap": {"brightness": 0.5}}})
s = ask({"cmd": "get_settings"})
assert r.get("ok") and s["settings"]["tonemap"]["brightness"] == 0.5, ("set_settings did not apply", r, s)
assert s["unsaved"] and ask({"cmd": "status"})["status"]["unsaved"], "change not reported as unsaved"
ask({"cmd": "set_settings", "patch": {"geometry": {"pattern": "grid"}}})
r = ask({"cmd": "revert"})
assert r["settings"]["tonemap"]["brightness"] != 0.5 and not r["unsaved"], ("revert", r)
assert r["settings"]["geometry"]["pattern"] == "grid", "revert must leave a live pattern alone"
assert ask({"cmd": "get_saved"})["settings"]["geometry"]["pattern"] == "off"
# Logging: recent lines over the socket, and the level changes live.
lg = ask({"cmd": "log"})
assert lg.get("ok") and lg["level"] == "info" and lg["last"] > 0, lg
assert any(l["module"] == "gpu" and "Vulkan device" in l["message"] for l in lg["lines"]), lg["lines"][:5]
# FFmpeg's own messages come through the logger, never as warnings for routine probing.
assert not any(l["module"] == "libav" and l["level"] == "warn" for l in lg["lines"]), lg["lines"]
assert all({"seq", "time", "level", "module", "message"} <= set(l) for l in lg["lines"])
ask({"cmd": "set_settings", "patch": {"log_level": "debug"}})
import time as _t
for _ in range(50):
    lg2 = ask({"cmd": "log", "after": lg["last"]})
    if lg2["level"] == "debug" and any(l["message"] == "log level: debug" for l in lg2["lines"]):
        break
    _t.sleep(0.1)
else:
    raise AssertionError(("log level did not change live", lg2))
assert all(l["seq"] > lg["last"] for l in lg2["lines"])
# Debug logging turns itself off after log_debug_hours (here ~2 s).
ask({"cmd": "set_settings", "patch": {"log_debug_hours": 0.0005}})
for _ in range(80):
    if ask({"cmd": "log", "after": lg2["last"]})["level"] == "info":
        break
    _t.sleep(0.1)
else:
    raise AssertionError("debug logging did not turn itself off")
assert ask({"cmd": "get_settings"})["settings"]["log_level"] == "info"
ask({"cmd": "set_settings", "patch": {"log_debug_hours": 24}})
# A trace stops by itself at its size limit.
import os as _os, tempfile as _tf
tp = _os.path.join(_tf.mkdtemp(), "t.jsonl")
assert ask({"cmd": "trace", "path": tp, "max_mb": 0.01})["tracing"]
for _ in range(100):
    if any("stopped at its size limit" in l["message"] for l in ask({"cmd": "log", "after": lg["last"]})["lines"]):
        break
    _t.sleep(0.1)
else:
    raise AssertionError("trace did not stop at its limit")
assert 10000 <= _os.path.getsize(tp) < 12000, _os.path.getsize(tp)
# The web UI's picture: its own copy at the asked width once frames come in.
import base64, time
for _ in range(50):
    sc = ask({"cmd": "scopes", "preview_width": 640, "preview_every_ms": 0})
    if sc.get("preview", {}).get("source_width") == 640:
        break
    time.sleep(0.1)
pv = sc["preview"]
assert pv["source_width"] == 640 and pv["width"] == 640, ("no sharp preview", {k: pv[k] for k in pv if k != "rgb_b64"})
rgb = base64.b64decode(pv["rgb_b64"])
assert len(rgb) == pv["width"] * pv["height"] * 3 and max(rgb) > 0, "empty preview"
print("status, get_settings, set_settings, unsaved, revert and preview ok")
EOF
then pass "status over the socket"; else fail "control socket"; tail -5 "$WORK/sock.log"; fi
kill "$KPID" 2>/dev/null; wait "$KPID" 2>/dev/null || true

# ---------------------------------------------------------------------------
say "Virtual inputs: own settings per source"
VSOCK="$WORK/v.sock"; VCONF="$WORK/v.json"
"$K" -c /dev/null --print-settings -s "{$SMALL}" 2>/dev/null >"$VCONF"
"$K" -c "$VCONF" --socket "$VSOCK" -i testcapture -o null-paced >"$WORK/vin.log" 2>&1 &
VPID=$!
for _ in $(seq 50); do [[ -S "$VSOCK" ]] && break; sleep 0.1; done
if python3 - "$VSOCK" "$VCONF" <<'EOF'
import json, socket, sys, time
s = socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect(sys.argv[1])
f = s.makefile("rw")
def ask(**req):
    f.write(json.dumps(req) + "\n"); f.flush()
    return json.loads(f.readline())
def change(**patch):
    r = ask(cmd="set_settings", patch=patch)
    assert r["ok"], r
    return r["settings"]
def game():  # what the render loop really does
    return ask(cmd="status")["status"]["game_mode"]
def wait_game(want):
    for _ in range(100):
        if game() == want:
            return
        time.sleep(0.1)
    raise AssertionError(f"game mode did not become {want}")
change(input={"game_mode": "off", "virtual_inputs": {
    "in01": {"name": "Player", "port": "testcapture"}, "in02": {"name": "Console", "port": "testcapture"}}})
change(input={"selected": "in02"})
change(input={"game_mode": "on"}, tonemap={"brightness": 0.5})
wait_game(True)
v = change(input={"selected": "in01"})
assert v["input"]["game_mode"] == "off" and v["tonemap"]["brightness"] == 0, v["input"]
wait_game(False)
assert ask(cmd="status")["status"]["virtual_input"] == {"id": "in01", "name": "Player"}
assert ask(cmd="save")["ok"]
saved = json.load(open(sys.argv[2]))
assert saved["input"]["virtual_inputs"]["in02"]["settings"] == {"input": {"game_mode": "on"}, "tonemap": {"brightness": 0.5}}, saved["input"]
assert saved["tonemap"]["brightness"] == 0
v = change(input={"selected": "in02"})
assert v["tonemap"]["brightness"] == 0.5
assert not ask(cmd="get_settings")["unsaved"], "switching inputs counted as a change"
wait_game(True)
# Undo stays on the input being watched; saving for all inputs shares the change.
change(look={"contrast": 0.5})
r = ask(cmd="revert")
assert r["settings"]["input"]["selected"] == "in02" and r["settings"]["look"]["contrast"] == 0 and not r["unsaved"], r["settings"]["input"]
change(look={"contrast": 0.5})
assert ask(cmd="save", scope="all")["ok"] and not ask(cmd="get_settings")["unsaved"]
assert change(input={"selected": "in01"})["look"]["contrast"] == 0.5
assert not ask(cmd="set_settings", patch={"input": {"selected": "in09"}})["ok"]
print("own settings applied on switching, saved, reverted and shared")
EOF
then pass "virtual inputs"; else fail "virtual inputs"; tail -5 "$WORK/vin.log"; fi
kill "$VPID" 2>/dev/null; wait "$VPID" 2>/dev/null || true

# ---------------------------------------------------------------------------
say "Aspect lock"
# The clip fills its 16:9 frame. Locked to 2.39 its top and bottom go; "hold"
# locks what is on the screen; the lock ends with the film unless it is kept.
LSOCK="$WORK/lock.sock"
"$K" -c /dev/null --socket "$LSOCK" -i "file:$CLIP" -o null-paced \
    -s "{$BASE,\"input\":{\"loop\":true},\"interp\":{\"enabled\":false}}" >"$WORK/lock.log" 2>&1 &
LPID=$!
for _ in $(seq 100); do [[ -S "$LSOCK" ]] && break; sleep 0.1; done
if python3 - "$LSOCK" "$CLIP" "$WORK/lock_film2.mkv" <<'EOF'
import json, shutil, socket, sys, time
s = socket.socket(socket.AF_UNIX); s.settimeout(10); s.connect(sys.argv[1])
f = s.makefile("rw")
def ask(cmd, **kw):
    f.write(json.dumps(dict(kw, cmd=cmd)) + "\n"); f.flush()
    r = json.loads(f.readline())
    assert r["ok"], r
    return r
def lock(**a):
    return ask("set_settings", patch={"aspect": a})["settings"]["aspect"]
def until(what, test):
    for _ in range(300):
        st = ask("status")["status"]
        if test(st):
            return st
        time.sleep(0.1)
    raise AssertionError((what, st["aspect"], st["aspect_lock"]))
near = lambda a, b: abs(a - b) < 0.02
st = until("film on", lambda st: st["counters"]["presented"] > 5 and st["aspect"]["ratio"] > 1)
free = st["aspect"]["ratio"]
lock(lock="ratio", lock_ratio=2.39)
st = until("locked", lambda st: st["aspect"]["lock"] == "ratio")
assert near(st["aspect"]["ratio"], 2.39) and near(st["aspect"]["detected"], free), st["aspect"]
assert not st["unsaved"], "one film's lock is not a change to save"
ask("revert")
assert ask("get_settings")["settings"]["aspect"]["lock"] == "ratio", "revert keeps this film's lock"
lock(lock="auto")
until("auto", lambda st: near(st["aspect"]["ratio"], free) and st["aspect"]["lock"] == "auto")
a = lock(lock="hold")
assert a["lock"] == "ratio" and near(a["lock_ratio"], free), a
ask("key", code=0x174)  # the Aspect / Zoom button lets go...
until("button off", lambda st: st["aspect_lock"]["lock"] == "auto")
ask("key", code=0x174)  # ...and locks
until("button on", lambda st: st["aspect_lock"]["lock"] == "ratio")
shutil.copy(sys.argv[2], sys.argv[3])
ask("set_settings", patch={"input": {"path": sys.argv[3]}})
until("next film: auto", lambda st: st["aspect_lock"]["lock"] == "auto" and st["playback"].get("path") == sys.argv[3])
lock(lock="ratio", lock_ratio=2.0, lock_keep=True)
ask("set_settings", patch={"input": {"path": sys.argv[2]}})
st = until("kept", lambda st: st["playback"].get("path") == sys.argv[2] and near(st["aspect"]["ratio"], 2.0))
assert st["unsaved"]
print("locked, held, let go by the button, over with the film, kept when asked")
EOF
then pass "aspect lock"; else fail "aspect lock"; tail -5 "$WORK/lock.log"; fi
kill "$LPID" 2>/dev/null; wait "$LPID" 2>/dev/null || true

# ---------------------------------------------------------------------------
say "Opening a file and seeking while paused"
# The new picture holds: the engine must not race on toward the time it was
# paused at in the old file, and playback resumes from the picture shown, not
# from where a clock left running would be.
PSOCK="$WORK/paused.sock"
for n in 1 2; do
    ffmpeg -loglevel error -y -f lavfi -i "testsrc2=s=320x180:r=24:d=30" -c:v mpeg4 -q:v 5 -g 24 "$WORK/paused$n.mkv"
done
"$K" -c /dev/null --socket "$PSOCK" -i "file:$WORK/paused1.mkv" -o null-paced \
    -s "{$BASE,\"interp\":{\"enabled\":false}}" >"$WORK/paused.log" 2>&1 &
PPID_K=$!
for _ in $(seq 100); do [[ -S "$PSOCK" ]] && break; sleep 0.1; done
if python3 - "$PSOCK" "$WORK/paused2.mkv" <<'EOF'
import json, socket, sys, time
s = socket.socket(socket.AF_UNIX); s.settimeout(10); s.connect(sys.argv[1])
f = s.makefile("rw")
def ask(cmd, **kw):
    f.write(json.dumps(dict(kw, cmd=cmd)) + "\n"); f.flush()
    r = json.loads(f.readline())
    assert r["ok"], r
    return r
def status():
    st = ask("status")["status"]
    return st, st["playback"].get("position", -1), st["counters"]
def until(what, test):
    for _ in range(300):
        got = status()
        if test(*got):
            return got
        time.sleep(0.05)
    raise AssertionError((what, got[1], got[2]))
def holds_then_plays(what, at):
    # Let the first pictures through, then nothing may move for 2 s.
    shown = status()[2]["presented"]
    until(what + ": shown", lambda st, p, c: c["presented"] > shown + 10)
    _, p0, c0 = status()
    assert abs(p0 - at) < 0.1, (what, "wrong picture", p0)
    time.sleep(2)
    _, p1, c1 = status()
    assert p1 == p0, (what, "moved while paused", p0, p1)
    assert c1["ingested"] - c0["ingested"] < 24, (what, "took frames while paused", c0, c1)
    ask("pause", on=False)
    # The first picture after resuming follows the one held.
    _, p2, _ = until(what + ": resumed", lambda st, p, c: p != p1)
    assert 0 < p2 - p1 < 1, (what, "jumped on resuming", p1, p2)
    until(what + ": plays on", lambda st, p, c: p > p2 + 0.5)
ask("seek", to=20)
until("playing", lambda st, p, c: p > 20.2)
ask("pause", on=True)
until("paused", lambda st, p, c: st["playback"]["state"] == "paused")
ask("set_settings", patch={"input": {"path": sys.argv[2]}})
until("next film", lambda st, p, c: st["playback"].get("path") == sys.argv[2] and 0 <= p < 15)
holds_then_plays("file opened while paused", 0)
for to in (15, 5):  # forward, then back
    ask("pause", on=True)
    until("paused", lambda st, p, c: st["playback"]["state"] == "paused")
    ask("seek", to=to)
    until("seek", lambda st, p, c: abs(p - to) < 0.5)
    holds_then_plays("seek to %d s while paused" % to, to)
print("held the new picture and played on from it: file opened, seek forward, seek back")
EOF
then pass "open and seek while paused"; else fail "open and seek while paused"; tail -5 "$WORK/paused.log"; fi
kill "$PPID_K" 2>/dev/null; wait "$PPID_K" 2>/dev/null || true

say "A cut held on screen while paused is counted once"
HSOCK="$WORK/held.sock"
make_flash
"$K" -c /dev/null --socket "$HSOCK" -i "file:$WORK/flash.mkv" -o null-paced \
    -s "{${BASE/\"loop\":false/\"loop\":true},\"interp\":{\"enabled\":true,\"flow_fail\":100}}" >"$WORK/held.log" 2>&1 &
HPID=$!
for _ in $(seq 100); do [[ -S "$HSOCK" ]] && break; sleep 0.1; done
if python3 - "$HSOCK" <<'EOF'
import json, socket, sys, time
s = socket.socket(socket.AF_UNIX); s.settimeout(10); s.connect(sys.argv[1])
f = s.makefile("rw")
def ask(cmd, **kw):
    f.write(json.dumps(dict(kw, cmd=cmd)) + "\n"); f.flush()
    r = json.loads(f.readline())
    assert r["ok"], r
    return r
counters = lambda: ask("status")["status"]["counters"]
def shown(n):  # wait until n more refreshes were shown, however slow the machine
    p, until = counters()["presented"], time.time() + 20
    while counters()["presented"] < p + n:
        assert time.time() < until, "nothing shown any more"
        time.sleep(0.01)
# A refresh at a time to a moment between two frames with a cut between them
# that Motion passes over (a flash), nearer to the second. A held film does not
# loop: at its end, let it play on and hold it again.
def find_cut():
    for _ in range(20):
        ask("freeze", on=False); shown(20)
        ask("freeze", on=True); shown(2)
        still, last = 0, None
        while still < 10:
            was = counters()["cuts_ignored"]
            ask("step", n=1); shown(2)
            st = ask("status")["status"]; c = st["counters"]
            if c["cuts_ignored"] != was and 0.5 <= st["cadence"]["t"] < 1:
                return c
            still = still + 1 if st["cadence"] == last else 0
            last = st["cadence"]
    raise AssertionError("no cut found")
c = find_cut()
shown(21)
d = counters()
for k in ("scene_cuts", "cuts_ignored"):
    assert d[k] <= c[k] + 1, (k, "counted again while held", c, d)
print("one cut, one count, over %d refreshes" % (d["presented"] - c["presented"]))
EOF
then pass "held cut counted once"; else fail "held cut counted once"; tail -5 "$WORK/held.log"; fi
kill "$HPID" 2>/dev/null; wait "$HPID" 2>/dev/null || true

# ---------------------------------------------------------------------------
say "Split-screen compare"
# Held: turning compare on holds the settings of that moment as the right half;
# the left keeps following changes. Checked against the same picture tapped
# without a comparison, either way. Motion: the right half is the real frame.
CSOCK="$WORK/cmp.sock"
# Tone mapping off: its curve glides in over a number of frames, which takes
# seconds on a slow software GPU; the comparison doesn't need it.
"$K" -c /dev/null --socket "$CSOCK" -i patterns:colour_bars -o null-paced \
    -s "{$PB,\"tonemap\":{\"enabled\":false}}" >"$WORK/cmp.log" 2>&1 &
CPID=$!
for _ in $(seq 100); do [[ -S "$CSOCK" ]] && break; sleep 0.1; done
if python3 - "$CSOCK" "$WORK" <<'EOF'
import json, os, socket, struct, sys, time
s = socket.socket(socket.AF_UNIX); s.settimeout(10); s.connect(sys.argv[1])
f = s.makefile("rw")
def ask(req):
    f.write(json.dumps(req) + "\n"); f.flush()
    return json.loads(f.readline())
def tap(name):
    p = os.path.join(sys.argv[2], name + ".pfm")
    time.sleep(0.6)  # a few frames with the new settings
    assert ask({"cmd": "tap", "stage": "final", "path": p})["ok"]
    for _ in range(200):
        if os.path.exists(p) and os.path.getsize(p) > 0:
            break
        time.sleep(0.05)
    time.sleep(0.2)
    d = open(p, "rb").read().split(b"\n", 3)
    w, h = map(int, d[1].split()); le = float(d[2]) < 0
    def px(x, y):
        return struct.unpack_from(("<" if le else ">") + "3f", d[3], 12 * ((h - 1 - y) * w + x))
    return px
near = lambda a, b: max(abs(p - q) for p, q in zip(a, b)) < 0.01
SPOTS = [(x, y) for y in (60, 180, 300) for x in (40, 200, 300, 340, 450, 600)]
def settled(name):
    # Wait until two taps in a row agree (settings reach the screen within a
    # few frames, which can take a while on a slow runner).
    prev = tap(name + "_0")
    for i in range(1, 20):
        cur = tap(name + "_" + str(i))
        if all(max(abs(p - q) for p, q in zip(prev(*xy), cur(*xy))) < 0.002 for xy in SPOTS):
            return cur
        prev = cur
    raise AssertionError("picture never settled: " + name)
b = settled("cmp_b")                                # saturation 0
ask({"cmd": "set_settings", "patch": {"compare": {"mode": "held", "layout": "split"}}})
ask({"cmd": "set_settings", "patch": {"look": {"saturation": -1}}})
c = settled("cmp_split")
ask({"cmd": "set_settings", "patch": {"compare": {"mode": "off"}}})
a = settled("cmp_a")                                # saturation -1
for x, y in SPOTS:
    want = a(x, y) if x < 320 else b(x, y)
    assert near(c(x, y), want), ("split picture", x, y, c(x, y), a(x, y), b(x, y))
line = c(320, 180)
assert all(abs(v - 0.5) < 0.02 for v in line), ("line at the split", line)
assert not near(a(450, 180), b(450, 180)), "the two settings must differ here"
# Whole: all of the picture in each half, at half size and centred in height.
ask({"cmd": "set_settings", "patch": {"compare": {"mode": "off"}, "look": {"saturation": 0}}})
settled("cmp_b2")
ask({"cmd": "set_settings", "patch": {"compare": {"mode": "held", "layout": "whole", "line": False}}})
ask({"cmd": "set_settings", "patch": {"look": {"saturation": -1}}})
w = settled("cmp_whole")
for x, y in [(23, 31), (120, 60), (210, 61), (300, 90), (410, 120), (510, 60), (600, 300)]:
    lx, wy = x // 2, 90 + y // 2
    assert near(w(lx, wy), a(x, y)), ("left picture", x, y, w(lx, wy), a(x, y))
    assert near(w(320 + lx, wy), b(x, y)), ("right picture", x, y, w(320 + lx, wy), b(x, y))
for x in (40, 300, 340, 600):
    assert max(w(x, 40)) < 0.01 and max(w(x, 320)) < 0.01, ("black above and below", x)
# Original: the right half has none of the look; the left keeps it.
ask({"cmd": "set_settings", "patch": {"compare": {"mode": "original", "layout": "split", "line": False}}})
o = settled("cmp_original")
for x, y in SPOTS:
    want = a(x, y) if x < 320 else b(x, y)
    assert near(o(x, y), want), ("original", x, y, o(x, y), want)
# Saved as a picture: the same two halves, as an ordinary PNG.
def capture(name):
    p = os.path.join(sys.argv[2], name)
    if os.path.exists(p): os.unlink(p)
    r = ask({"cmd": "compare_capture", "path": p})
    assert r["ok"], r
    for _ in range(200):
        r = ask({"cmd": "compare_capture_status"})
        if r["state"] in ("done", "failed"): break
        time.sleep(0.05)
    return r
r = capture("cmp_saved.png")
assert r["state"] == "done" and r["mode"] == "original", r
assert open(r["path"], "rb").read(8) == b"\x89PNG\r\n\x1a\n"
r = ask({"cmd": "compare_hold"})
assert r["ok"] and r["compare"]["mode"] == "held", r
assert ask({"cmd": "get_saved"})["settings"]["compare"]["mode"] == "off", "compare must never be saved"
ask({"cmd": "set_settings", "patch": {"compare": {"mode": "off"}}})
r = ask({"cmd": "compare_capture", "path": os.path.join(sys.argv[2], "no.png")})
assert not r["ok"] and "Compare" in r["error"], r
print("split: left = current, right = held, line at the split; whole: both pictures complete; hold command; never saved")
EOF
then pass "compare held"; else fail "compare held"; tail -5 "$WORK/cmp.log"; fi
kill "$CPID" 2>/dev/null; wait "$CPID" 2>/dev/null || true
if run cmp_motion_off -i "file:$CLIP" -o "y4m:$WORK/cmp_mo_off.y4m" -n 8 -s "{$BASE,\"interp\":{\"enabled\":true}}" &&
   run cmp_motion -i "file:$CLIP" -o "y4m:$WORK/cmp_mo.y4m" -n 8 -s "{$BASE,\"interp\":{\"enabled\":true},\"compare\":{\"mode\":\"motion\",\"layout\":\"split\",\"line\":false}}"; then
    # Right half: the real frame where the left is made (frame 2 is made), so
    # only the right differs from the run without a comparison.
    half_psnr() { # crop
        ffmpeg -hide_banner -i "$WORK/cmp_mo_off.y4m" -i "$WORK/cmp_mo.y4m" -filter_complex \
            "[0:v]select=eq(n\\,2),setpts=0,crop=$1[a];[1:v]select=eq(n\\,2),setpts=0,crop=$1[b];[a][b]psnr" \
            -f null - 2>&1 | grep -o 'average:[0-9.inf]*' | cut -d: -f2
    }
    l=$(half_psnr "iw/2-8:ih:0:0")
    r=$(half_psnr "iw/2-8:ih:iw/2+8:0")
    if python3 -c "import sys; l, r = float('$l'), float('$r'); sys.exit(0 if l >= 40 and r < l - 3 else 1)" 2>/dev/null; then
        pass "compare motion (left $l dB, right $r dB vs no compare)"
    else fail "compare motion: left $l dB, right $r dB"; fi
fi

# ---------------------------------------------------------------------------
say "AI upscaling"
# A 320x180 film with black bars on a 640x360 output. The bundled network's
# shaders are slow to build on lavapipe, so only the small one runs here; the
# live checks use a trivial shader that doubles the size and lifts the
# brightness, which also makes the two sides easy to tell apart.
ffmpeg -loglevel error -y -f lavfi -i "testsrc2=s=640x360:r=24000/1001:d=4" \
    -vf "scale=320:180:flags=area,drawbox=0:0:320:24:black:fill,drawbox=0:156:320:24:black:fill" \
    -c:v ffv1 -g 12 -pix_fmt yuv420p -color_primaries bt709 -color_trc bt709 -colorspace bt709 "$WORK/small.mkv"
cat >"$WORK/double.glsl" <<'EOF'
//!HOOK LUMA
//!BIND LUMA
//!DESC double the size, brighter
//!WIDTH LUMA.w 2 *
//!HEIGHT LUMA.h 2 *
//!WHEN OUTPUT.w LUMA.w / 1.3 > OUTPUT.h LUMA.h / 1.3 > *
vec4 hook() { return vec4(LUMA_tex(LUMA_pos).x * 0.8 + 0.1, 0.0, 0.0, 1.0); }
EOF
printf '//!HOOK LUMA\n//!BIND LUMA\n//!DESC broken\nvec4 hook() { return nonsense(1); }\n' >"$WORK/broken.glsl"
ai() { # NAME FRAMES SCALING [EXTRA]: a run of the small film
    run "ai_$1" -i "file:$WORK/small.mkv" -o "y4m:$WORK/ai_$1.y4m" -n "$2" -s "{$BASE,\"scaling\":{$3}${4:-}}" >/dev/null
}
ai_psnr() { # a b [crop]: over all frames
    ffmpeg -hide_banner -i "$WORK/ai_$1.y4m" -i "$WORK/ai_$2.y4m" -filter_complex \
        "[0:v]crop=${3:-iw:ih:0:0}[a];[1:v]crop=${3:-iw:ih:0:0}[b];[a][b]psnr" -f null - 2>&1 | grep -o 'average:[0-9.inf]*' | cut -d: -f2
}
at_least() { [[ "$1" == inf ]] || python3 -c "import sys; sys.exit(0 if float('$1') >= $2 else 1)" 2>/dev/null; }
C4F16='"upscale":true,"ai_upscaler":"artcnn_c4f16"'
FILE="\"upscale\":true,\"ai_upscaler\":\"file\",\"ai_shader_path\":\"$WORK/double.glsl\""
# Off is the picture as it always was, and so is everything that keeps it from being used.
if ai plain 12 '"upscale":true' && ai off 12 '"upscale":true,"ai_upscaler":"off"' &&
   ai broken 12 "\"upscale\":true,\"ai_upscaler\":\"file\",\"ai_shader_path\":\"$WORK/broken.glsl\"" &&
   ai missing 12 '"upscale":true,"ai_upscaler":"file","ai_shader_path":"/nonexistent.glsl"' &&
   ai game 12 "$C4F16" ',"input":{"game_mode":"on","loop":false}' && ai game_off 12 '"upscale":true' ',"input":{"game_mode":"on","loop":false}' &&
   ai noup 12 '"ai_upscaler":"artcnn_c4f16"' && ai noup_off 12 '"upscale":false'; then
    same=1
    for pair in off:plain broken:plain missing:plain game:game_off noup:noup_off; do
        cmp -s "$WORK/ai_${pair%%:*}.y4m" "$WORK/ai_${pair##*:}.y4m" || { same=0; fail "AI upscaling: ${pair%%:*} is not bit-identical to ${pair##*:}"; }
    done
    (( same )) && pass "off, a broken or missing shader, game mode and Upscale off: bit-identical to no AI upscaling"
    if [[ "$(grep -c 'warn  ai' "$WORK/ai_broken.log")" == 1 && "$(grep -c 'warn  ai' "$WORK/ai_missing.log")" == 1 ]]; then
        pass "a shader that fails is logged once"
    else
        fail "failed shader log lines"; grep 'ai  ' "$WORK/ai_broken.log" "$WORK/ai_missing.log"
    fi
fi
# The network: used, a different picture, but the same one in the same place
# (half a pixel off, or bars cut wrongly, falls far below this).
MO=',"interp":{"enabled":true,"flow_width":320}'
if ai motion_off 30 '"upscale":true' "$MO" && ai motion 30 "$C4F16" "$MO"; then
    grep -q "AI upscaling: ArtCNN C4F16, 320x180 -> 640x360" "$WORK/ai_motion.log" && pass "the network runs" \
        || { fail "the network did not run"; tail -5 "$WORK/ai_motion.log"; }
    p=$(ai_psnr motion_off motion); a=$(counter ai_motion_off synthesised); b=$(counter ai_motion synthesised)
    if at_least "$p" 34 && [[ "$p" != inf && "$a" == "$b" ]] && (( b > 0 )); then
        pass "with black bars and Motion: PSNR $p dB against the normal upscaler, $b frames made by both"
    else
        fail "AI upscaling with Motion: PSNR $p dB, made $a / $b"
    fi
fi
# Built shaders are kept in the service's cache folder. The file only saves
# time: any state of it gives the same picture.
mkdir -p "$WORK/cache/good" "$WORK/cache/junk" "$WORK/cache/cut" "$WORK/cache/flip"
CF=shaders.cache
cached() { CACHE_DIRECTORY="$WORK/cache/$1" ai "cache_$2" 6 "$C4F16"; }
loaded() { grep -o "$CF: [0-9]* shaders" "$WORK/ai_cache_$1.log" | grep -o ' [0-9]*' | tr -d ' '; }
if ai cache_none 6 "$C4F16" && cached good first && [[ -s "$WORK/cache/good/$CF" ]] && cached good second; then
    head -c 5000 /dev/urandom >"$WORK/cache/junk/$CF"
    head -c $(( $(stat -c %s "$WORK/cache/good/$CF") / 2 )) "$WORK/cache/good/$CF" >"$WORK/cache/cut/$CF"
    python3 -c "b = bytearray(open('$WORK/cache/good/$CF', 'rb').read()); b[len(b) // 2] ^= 255; open('$WORK/cache/flip/$CF', 'wb').write(b)"
    same=1
    { cached junk junk && cached cut cut && cached flip flip && cached missing missing; } || same=0
    for n in first second junk cut flip missing; do
        cmp -s "$WORK/ai_cache_none.y4m" "$WORK/ai_cache_$n.y4m" || { same=0; fail "shader cache: $n changes the picture"; }
    done
    if (( same )) && [[ "$(loaded first)" == 0 && "$(loaded junk)" == 0 ]] && (( $(loaded second) > 0 )) &&
       grep -q "can't write the shader cache" "$WORK/ai_cache_missing.log"; then
        pass "shader cache: $(loaded second) shaders used again; junk, cut short, damaged, no folder: same picture"
    else
        fail "shader cache: loaded $(loaded first) / $(loaded second), junk $(loaded junk)"
    fi
else
    fail "shader cache: not written"
fi
# Subtitles are placed by the film's size, not the enlarged picture's.
printf '1\n00:00:00,000 --> 00:00:09,000\nKestrel subtitle check\n\n' > "$WORK/small.srt"
SUB=',"subtitles":{"mode":"on","languages":"en"}'
if ai subs_off 4 '"upscale":true' "$SUB" && ai subs 4 "$C4F16" "$SUB"; then
    p=$(ai_psnr subs_off subs "iw:ih/3:0:ih*2/3"); q=$(ai_psnr plain subs_off "iw:ih/3:0:ih*2/3")
    { at_least "$p" 34 && ! at_least "$q" 34; } && pass "subtitles in the same place ($p dB)" \
        || fail "subtitles move with AI upscaling: $p dB (without any: $q dB)"
fi
rm -f "$WORK/small.srt"
# Live: switched while playing, and compared on a held frame.
# (Deband off: it varies from refresh to refresh, also on a held frame.)
ASOCK="$WORK/ai.sock"
"$K" -c /dev/null --socket "$ASOCK" -i "file:$WORK/small.mkv" -o null-paced \
    -s "{${BASE/\"loop\":false/\"loop\":true},\"tonemap\":{\"enabled\":false},\"scaling\":{\"upscale\":true,\"deband\":false,\"ai_shader_path\":\"$WORK/double.glsl\"},\"interp\":{\"enabled\":true,\"flow_width\":320}}" \
    >"$WORK/ai_live.log" 2>&1 &
APID=$!
for _ in $(seq 100); do [[ -S "$ASOCK" ]] && break; sleep 0.1; done
if python3 - "$ASOCK" "$WORK" <<'EOF'
import json, os, re, socket, struct, sys, time
s = socket.socket(socket.AF_UNIX); s.settimeout(20); s.connect(sys.argv[1])
f = s.makefile("rw")
def ask(cmd, **kw):
    f.write(json.dumps(dict(kw, cmd=cmd)) + "\n"); f.flush()
    r = json.loads(f.readline())
    assert r["ok"], r
    return r
def change(**patch):
    ask("set_settings", patch=patch)
def until(what, test):
    for _ in range(300):
        st = ask("status")["status"]
        if test(st):
            return st
        time.sleep(0.1)
    raise AssertionError((what, st["ai_upscaling"], st["counters"], st["playback"]))
# A software GPU is over the time limit with any shader: no limit until the end.
ask("bypass", ai_limit=True)
ai = lambda v: change(scaling={"ai_upscaler": v})
state = lambda want: until("AI upscaling " + want, lambda st: st["ai_upscaling"]["state"] == want)
until("playing", lambda st: st["counters"]["presented"] > 10)
assert ask("status")["status"]["ai_upscaling"]["state"] == "off"
# Switched on and off while it plays, with Motion on: nothing fails.
for _ in range(4):
    ai("file"); state("active")
    n = ask("status")["status"]["counters"]["presented"]
    until("frames after on", lambda st: st["counters"]["presented"] > n + 20)
    ai("off"); state("off")
    n = ask("status")["status"]["counters"]["presented"]
    until("frames after off", lambda st: st["counters"]["presented"] > n + 20)
st = ask("status")["status"]
assert st["counters"]["render_errors"] == 0, st["counters"]
assert "upscale" in st["timings_ms"]["gpu"], st["timings_ms"]["gpu"]
# Frames made with it before the last switch are still waiting to be shown.
n = st["counters"]["ingested"]
until("frames made without it", lambda st: st["counters"]["ingested"] > n + 24)
# Held frame: the change shows at once, on the same film frame, still paused.
# Pause on a made frame, between two of the film's: that moment must be kept too.
for _ in range(60):
    ask("pause", on=True)
    until("paused", lambda st: st["playback"]["state"] == "paused")
    time.sleep(0.5)
    st = ask("status")["status"]
    if 0.2 < st["cadence"]["t"] < 0.8 and 0.3 < st["playback"]["position"] < 3:
        break
    ask("pause", on=False)
    time.sleep(0.31)
else:
    raise AssertionError("never paused on a made frame")
between = st["cadence"]["t"]
count = [0]
def tap():
    count[0] += 1
    p = os.path.join(sys.argv[2], "ai_tap%d.pfm" % count[0])
    ask("tap", stage="final", path=p)
    for _ in range(200):
        if os.path.exists(p) and os.path.getsize(p) >= 640 * 360 * 12:
            break
        time.sleep(0.05)
    d = open(p, "rb").read().split(b"\n", 3)
    w, h = map(int, d[1].split())
    v = struct.unpack("<%df" % (w * h * 3), d[3])
    os.unlink(p)
    return lambda x, y: v[3 * ((h - 1 - y) * w + x)+1]
SPOTS = [(x, y) for y in range(60, 300, 12) for x in list(range(10, 310, 12)) + list(range(330, 640, 12))]
def settled():
    prev = tap()
    for _ in range(40):
        time.sleep(0.5)
        cur = tap()
        if all(abs(prev(*p) - cur(*p)) < 0.002 for p in SPOTS):
            return cur
        prev = cur
    raise AssertionError("picture never settled")
def apart(a, b, spots):
    return sum(abs(a(*p) - b(*p)) for p in spots) / len(spots)
off = settled()
where = ask("status")["status"]["playback"]["position"]
ai("file"); state("active")
on = settled()
t = ask("status")["status"]["cadence"]["t"]
assert abs(t - between) < 0.02, ("not the same moment", between, t)
assert apart(on, off, SPOTS) > 0.02, ("the held frame did not change", apart(on, off, SPOTS))
change(compare={"mode": "upscaler", "layout": "split", "line": False})
c = settled()
L, R = [p for p in SPOTS if p[0] < 316], [p for p in SPOTS if p[0] > 324]
d = [apart(c, on, L), apart(c, off, L), apart(c, off, R), apart(c, on, R)]
assert d[0] < 0.01 and d[1] > 0.02, ("left half must be the AI picture", d)
assert d[2] < 0.01 and d[3] > 0.02, ("right half must be the normal upscaler's", d)
change(compare={"mode": "original"})
assert apart(settled(), on, R) > 0.02, "original must not be the AI picture"
# Held: the settings from before are kept as B, its upscaler too.
change(compare={"mode": "off"}); settled()
change(compare={"mode": "held"})
ai("off")
h = settled()
d = [apart(h, off, L), apart(h, on, R)]
assert max(d) < 0.01, ("held: left without, right with AI upscaling", d)
change(compare={"mode": "off"})
off2 = settled()
assert apart(off2, off, SPOTS) < 0.002, "back to the first picture"
st = ask("status")["status"]
assert st["playback"]["state"] == "paused" and abs(st["playback"]["position"] - where) < 0.001, (st["playback"], where)
assert st["counters"]["render_errors"] == 0, st["counters"]
ask("pause", on=False)
until("playing on", lambda st: st["playback"]["state"] == "playing" and st["playback"]["position"] != where)
# The real network can't keep up here: given up, with the reason.
ai("artcnn_c4f16"); state("active")
# Upscale switched off and on again keeps the network: not built a second time.
def built():
    return [float(m) for m in re.findall(r"ArtCNN C4F16.*first frame took (\d+) ms", open(sys.argv[2] + "/ai_live.log").read())]
change(scaling={"upscale": False}); state("idle")
change(scaling={"upscale": True}); state("active")
until("both logged", lambda st: len(built()) == 2)
assert built()[1] < built()[0] / 2, ("built again", built())
ask("bypass", ai_limit=False)
if "llvmpipe" not in ask("status")["status"]["output"]["gpu"]:
    # A real GPU is fast enough for this small film: it must not be given up.
    n = ask("status")["status"]["counters"]["ingested"]
    until("120 film frames", lambda st: st["counters"]["ingested"] > n + 120)
    assert ask("status")["status"]["ai_upscaling"]["state"] == "active"
    print("switched live; held frame: AI left, ewa_lanczossharp right; kept on a fast GPU")
    sys.exit()
st = until("given up", lambda st: st["ai_upscaling"]["state"] == "too_slow")
assert "too slow" in st["ai_upscaling"]["reason"], st["ai_upscaling"]
n = st["counters"]["presented"]
until("plays on", lambda st: st["counters"]["presented"] > n + 20)
assert ask("status")["status"]["ai_upscaling"]["state"] == "too_slow", "tried again on the same film"
print("switched live; held frame: AI left, ewa_lanczossharp right; given up when too slow")
EOF
then pass "AI upscaling live"; else fail "AI upscaling live"; grep -v "parse error" "$WORK/ai_live.log" | tail -8; fi
kill "$APID" 2>/dev/null; wait "$APID" 2>/dev/null || true

# ---------------------------------------------------------------------------
say "Logging into the journal: priorities marked, no own timestamps"
# systemd sets JOURNAL_STREAM to the device:inode of the stream it connected;
# here a file stands in for the journal stream.
JLOG="$WORK/journal.log"
: >"$JLOG"
if JOURNAL_STREAM="$(stat -c '%d:%i' "$JLOG")" "$K" -c /dev/null --socket '' -i testpattern -o null -n 4 \
        -s '{"display":{"width":640,"height":360},"interp":{"enabled":true,"flow_backend":"nvof"}}' 2>>"$JLOG" >/dev/null; then
    if grep -q '^<6>info  engine' "$JLOG" && grep -q '^<4>warn  flow' "$JLOG" && ! grep -qE '^[0-9]{2}:[0-9]{2}' "$JLOG"; then
        pass "journal lines carry priorities (<6> info, <4> warn)"
    else
        fail "journal format"; head -5 "$JLOG"
    fi
else
    fail "engine failed (journal run)"; tail -5 "$JLOG"
fi

# ---------------------------------------------------------------------------
say "Window output (X11)"
if command -v xvfb-run >/dev/null; then
    if xvfb-run -a -s "-screen 0 1280x720x24" timeout 60 "$K" -c /dev/null --socket '' -i "file:$CLIP" -o window -n 30 \
            -s "{$LOOP}" >"$WORK/window.log" 2>&1 && grep -q 'done: 30 presented' "$WORK/window.log"; then
        pass "30 frames to an X11 window"
    else
        fail "window output"; tail -10 "$WORK/window.log"
    fi
else
    echo "skipped (no xvfb-run)"
fi

# ---------------------------------------------------------------------------
say "Kodi input: a headless sway's output through the chain"
# Kodi itself is not needed: sway paints a solid colour, which must come out of
# Kestrel as the same colour as a BT.709 video of that colour (Kodi's menus are
# treated as video), and the run must not drop frames.
if command -v sway >/dev/null && command -v swaybg >/dev/null && grep -q 'kodi' <("$K" --help 2>&1); then
    SWAY_RT="$WORK/sway-run"; install -d -m 700 "$SWAY_RT"
    printf 'output HEADLESS-1 mode 640x360@60Hz\noutput * bg #203050 solid_color\nxwayland disable\n' >"$WORK/sway.conf"
    XDG_RUNTIME_DIR="$SWAY_RT" WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 \
        sway --unsupported-gpu -c "$WORK/sway.conf" >"$WORK/sway.log" 2>&1 &
    SWAY_PID=$!
    for _ in $(seq 50); do ls "$SWAY_RT"/wayland-* >/dev/null 2>&1 && break; sleep 0.1; done
    sleep 1 # swaybg draws the colour
    ffmpeg -loglevel error -y -f lavfi -i color=c=0x203050:s=640x360:r=60 -t 0.1 -c:v ffv1 -pix_fmt bgr0 \
        -color_primaries bt709 -color_trc bt709 -colorspace rgb "$WORK/kodi_ref.mkv"
    KBASE='"display":{"width":640,"height":360,"output":"sdr_bt709","gamma":"bt1886"},"calibration":{"enabled":false}'
    if run kodi -i "kodi:$SWAY_RT" -o "y4m:$WORK/kodi.y4m" -n 6 -s "{$KBASE}" &&
       run kodi_ref -i "file:$WORK/kodi_ref.mkv" -o "y4m:$WORK/kodi_ref.y4m" -n 3 -s "{$KBASE}"; then
        grep -q 'connected to' "$WORK/kodi.log" || fail "kodi: never connected to sway"
        if python3 - "$WORK/kodi.y4m" "$WORK/kodi_ref.y4m" <<'PY'
import sys
def centre_rgb(path):
    with open(path, "rb") as f:
        hdr = f.readline().split()
        w, h = int(hdr[1][1:]), int(hdr[2][1:])
        n, last = w * h * 2, None
        while f.readline():
            last = f.read(n * 3)
    i = (h // 2 * w + w // 2) * 2
    y, cb, cr = ((int.from_bytes(last[p * n + i:p * n + i + 2], "little") - o) / s
                 for p, o, s in ((0, 64, 876), (1, 512, 896), (2, 512, 896)))
    kr, kb = 0.2126, 0.0722
    r, b = y + 2 * (1 - kr) * cr, y + 2 * (1 - kb) * cb
    g = (y - kr * r - kb * b) / (1 - kr - kb)
    return [round(v * 255, 1) for v in (r, g, b)]
k, ref = centre_rgb(sys.argv[1]), centre_rgb(sys.argv[2])
print("kodi", k, "reference", ref)
sys.exit(0 if all(abs(a - b) <= 4 for a, b in zip(k, ref)) else 1)
PY
        then pass "Kodi input matches the same colour played as video"; else fail "kodi: colour differs from the video reference"; fi
        [[ "$(counter kodi presented)" == 6 ]] && pass "kodi: 6 presented" || fail "kodi: counters wrong"
    fi
    kill "$SWAY_PID" 2>/dev/null; wait "$SWAY_PID" 2>/dev/null || true

    # Remote keys reach the app: a terminal in place of Kodi records the first
    # two characters it is typed; Kestrel's "menu" and "info" keys must arrive
    # as C and I (Kodi's context-menu and info keys).
    if command -v foot >/dev/null; then
        KEYS_RT="$WORK/keys-run"; install -d -m 700 "$KEYS_RT"
        printf 'output HEADLESS-1 mode 320x180@60Hz\nxwayland disable\nexec foot bash -c "IFS= read -rn2 k; printf %%s \\"\\$k\\" > %s/keys.txt; sleep 60"\n' \
            "$WORK" >"$WORK/sway-keys.conf"
        XDG_RUNTIME_DIR="$KEYS_RT" WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 \
            sway --unsupported-gpu -c "$WORK/sway-keys.conf" >"$WORK/sway-keys.log" 2>&1 &
        SWAY_PID=$!
        for _ in $(seq 50); do ls "$KEYS_RT"/wayland-* >/dev/null 2>&1 && break; sleep 0.1; done
        sleep 2 # foot starts and takes the focus
        KSOCK="$WORK/keys.sock"
        "$K" -c /dev/null --socket "$KSOCK" -i "kodi:$KEYS_RT" -o null-paced -s '{"display":{"width":320,"height":180}}' \
            >"$WORK/keys.log" 2>&1 &
        KPID=$!
        for _ in $(seq 100); do [[ -S "$KSOCK" ]] && break; sleep 0.1; done
        sleep 1
        python3 - "$KSOCK" <<'PY'
import sys, time
import json, socket
for k in ("menu", "info"):
    s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1])
    s.sendall((json.dumps({"cmd": "key", "name": k}) + "\n").encode()); s.recv(4096); s.close()
    time.sleep(0.5)
PY
        sleep 1
        got="$(cat "$WORK/keys.txt" 2>/dev/null || true)"
        [[ "$got" == ci ]] && pass "remote keys reach the app (menu, info -> C, I)" || fail "kodi keys: got '$got', expected 'ci'"
        kill "$KPID" "$SWAY_PID" 2>/dev/null; wait "$KPID" "$SWAY_PID" 2>/dev/null || true
    else
        echo "foot not installed: key check skipped"
    fi
else
    echo "sway / swaybg not installed, or kestreld built without Wayland: skipped"
fi

# ---------------------------------------------------------------------------
say "Kodi hosted by Kestrel: a client's picture and keys"
# Kestrel is the compositor itself (input.kodi_host = kestrel, the default). A
# terminal (foot) connects in Kodi's place: its background colour must come out
# like the same colour played as video, and Kestrel's menu/info keys must
# arrive as C and I.
if command -v foot >/dev/null && grep -q 'kodi (hosted)' <("$K" --help 2>&1); then
    HOST_RT="$WORK/host-run"; install -d -m 700 "$HOST_RT"
    HSOCK="$HOST_RT/kodi-wayland"; KSOCK="$WORK/host.sock"
    "$K" -c /dev/null --socket "$KSOCK" -i kodi -o null-paced \
        -s "{\"display\":{\"width\":320,\"height\":180},\"input\":{\"kodi_socket\":\"$HSOCK\"}}" >"$WORK/host.log" 2>&1 &
    KPID=$!
    for _ in $(seq 100); do [[ -S "$HSOCK" && -S "$KSOCK" ]] && break; sleep 0.1; done
    # (foot is given the socket's name inside XDG_RUNTIME_DIR, not a full path.)
    XDG_RUNTIME_DIR="$HOST_RT" WAYLAND_DISPLAY=kodi-wayland \
        foot -o colors.background=203050 bash -c "IFS= read -r k; printf %s \"\$k\" > $WORK/host-keys.txt; sleep 60" \
        >"$WORK/host-foot.log" 2>&1 &
    FPID=$!
    sleep 3
    python3 - "$KSOCK" <<'PY'
import json, socket, sys, time
def send(req):
    s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1])
    s.sendall((json.dumps(req) + "\n").encode()); s.recv(4096); s.close()
    time.sleep(0.3)
for k in ("menu", "info"):  # remote names
    send({"cmd": "key", "name": k})
# raw key codes, as a keyboard: Shift+a, Enter
send({"cmd": "key", "code": 42, "state": "press"})
send({"cmd": "key", "code": 30})
send({"cmd": "key", "code": 42, "state": "release"})
send({"cmd": "key", "code": 28})
PY
    sleep 1
    grep -q "Kodi's picture 1920x1080 (shared memory)" "$WORK/host.log" && pass "the client's picture reaches the host" \
        || { fail "host: no picture from the client"; tail -5 "$WORK/host.log"; }
    got="$(cat "$WORK/host-keys.txt" 2>/dev/null || true)"
    [[ "$got" == ciA ]] && pass "keys reach the hosted client (menu, info -> c, i; Shift+a -> A)" \
        || fail "host keys: got '$got', expected 'ciA'"
    # The picture as video: same colour as a BT.709 clip of the background.
    python3 - "$KSOCK" "$WORK/host-preview.rgb" <<'PY'
import base64, json, socket, sys, time
def call(req):
    s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall((json.dumps(req) + "\n").encode())
    b = b""
    while not b.endswith(b"\n"):
        b += s.recv(1 << 20)
    s.close(); return json.loads(b)
call({"cmd": "scopes", "preview_width": 320}); time.sleep(0.6)
p = call({"cmd": "scopes", "preview_width": 320})["preview"]
d = call({"cmd": "status"})["status"]["delay"]  # still menus too: the picture is repeated
assert d and d["from"] == "kodi" and d["parts"][0]["id"] == "pickup" and min(q["ms"] for q in d["parts"]) >= 0, d
print("Kodi delay %.0f ms" % d["total_ms"])
rgb = base64.b64decode(p["rgb_b64"]); w, h = p["width"], p["height"]
i = ((h * 3 // 4) * w + w * 3 // 4) * 3
print("host preview colour", tuple(rgb[i:i + 3]))
open(sys.argv[2], "w").write(" ".join(str(v) for v in rgb[i:i + 3]))
PY
    read -r pr pg pb <"$WORK/host-preview.rgb" || true
    (( ${pr:-0} > 15 && ${pr:-0} < 45 && ${pg:-0} > 35 && ${pg:-0} < 65 && ${pb:-0} > 65 && ${pb:-0} < 105 )) \
        && pass "the client's colour comes through ($pr, $pg, $pb for 32, 48, 80)" || fail "host colour: ($pr, $pg, $pb)"
    kill "$FPID" "$KPID" 2>/dev/null; wait "$FPID" "$KPID" 2>/dev/null || true
else
    echo "foot not installed, or kestreld built without Wayland: skipped"
fi

# ---------------------------------------------------------------------------
say "Direct display output: picture by name, other port lit for sound (pretend displays)"
if command -v gcc >/dev/null && gcc -shared -fPIC -o "$WORK/fake.so" "$ROOT/tests/fake_displays.c" -ldl -lpthread; then
    both() { printf 'RECEIVER (HDMI-1)\nSCREEN 4K (HDMI-0)\n' >"$WORK/displays"; }
    both
    FAKE_DISPLAYS="$WORK/displays" LD_PRELOAD="$WORK/fake.so" "$K" -c /dev/null --socket "$WORK/fd.sock" -i "file:$CLIP" \
        -o display -s '{"display":{"width":640,"height":360},"input":{"loop":true},"output":{"display_name":"screen 4k"},"audio":{"light_ports":true}}' \
        >"$WORK/fd.log" 2>&1 &
    FDPID=$!
    # Waits up to 15 s until the lit ports are as given (a JSON list).
    lit() {
        python3 - "$ROOT/ui" "$WORK/fd.sock" "$1" "${2:-}" <<'PY'
import json, sys, time
sys.path.insert(0, sys.argv[1])
from kestrel_ui.engine_client import EngineClient, EngineError
e = EngineClient(sys.argv[2], timeout=5)
want, end, s = json.loads(sys.argv[3]), time.time() + 15, None
while time.time() < end:
    try:
        if sys.argv[4]:
            e.call("set_settings", patch=json.loads(sys.argv[4]))
            sys.argv[4] = ""
        s = e.call("status")["status"]
        if s["sound_ports"]["lit"] == want and s["output"]["display"] == "SCREEN 4K (HDMI-0)":
            sys.exit(0)
    except EngineError:
        pass
    time.sleep(0.3)
print(s and (s["output"], s["sound_ports"]))
sys.exit(1)
PY
    }
    ALL='["RECEIVER (HDMI-1)"]'
    lit "$ALL" && pass "picture on the named screen, the other port lit" || fail "displays: wrong ports"
    printf 'RECEIVER (HDMI-1)\nOTHER (HDMI-0)\nSCREEN 4K (HDMI-0)\n' >"$WORK/displays"; sleep 4
    lit "$ALL" && grep -q "OTHER (HDMI-0) is in the socket" "$WORK/fd.log" && pass "a screen in the picture's socket is left alone" || fail "displays: lit the picture's socket"
    both
    grep -q "lit for sound: Kestrel card" "$WORK/fd.log" && pass "the lit port shows Kestrel's card" || fail "displays: no card on the port"
    echo 'SCREEN 4K (HDMI-0)' >"$WORK/displays"; lit '[]' && pass "unplugged: let go" || fail "displays: unplugging"
    both; lit "$ALL" && pass "plugged in again: lit again" || fail "displays: plugging in again"
    for m in 1920,1080,true 640,360,false 1920,1080,true; do
        IFS=, read -r w h up <<<"$m"
        lit "$ALL" "{\"display\":{\"width\":$w,\"height\":$h},\"scaling\":{\"upscale\":$up}}" || fail "displays: mode switch"
        sleep 0.5
    done
    lit '[]' '{"audio":{"light_ports":false}}' && pass "switched off" || fail "displays: switching off"
    kill "$FDPID" 2>/dev/null; wait "$FDPID" && pass "no plane used twice, clean exit" || { fail "displays: kestreld crashed"; tail -5 "$WORK/fd.log"; }
else
    echo "no C compiler: skipped"
fi

# ---------------------------------------------------------------------------
say "Bitstream audio round trip (IEC 61937)"
for pair in ac3:ac3 dca:dts eac3:eac3; do
    enc=${pair%%:*}; ext=${pair##*:}
    src="$WORK/a.$ext"
    ffmpeg -loglevel error -y -f lavfi -i "sine=f=440:d=2:sample_rate=48000" -ac 6 -c:a "$enc" -strict -2 "$src"
    if ! "$K" --pack-audio "$src" "$WORK/$ext.iec" >"$WORK/$ext.pack" 2>&1; then
        fail "$ext: pack failed"; cat "$WORK/$ext.pack"; continue
    fi
    # The packer reports the carrier: 48 kHz x 2 for DD and DTS, 192 kHz x 2 for DD+.
    read -r rate ch < <(grep -o '[0-9]* Hz x [0-9]* ch' "$WORK/$ext.pack" | awk '{print $1, $4}')
    ffmpeg -loglevel error -y -f s16le -ar "$rate" -ac "$ch" -i "$WORK/$ext.iec" -c copy "$WORK/$ext.wav"
    if [[ "$ext" == eac3 ]]; then
        # FFmpeg reads DD+ bursts back too; compare the payload bytes.
        ffmpeg -loglevel error -y -f spdif -i "$WORK/$ext.wav" -c copy -f eac3 "$WORK/back.$ext" || true
    else
        ffmpeg -loglevel error -y -f spdif -i "$WORK/$ext.wav" -c copy -f "$ext" "$WORK/back.$ext"
    fi
    if cmp -s "$src" "$WORK/back.$ext"; then
        pass "$ext: bit-identical after packing ($rate Hz x $ch)"
    else
        fail "$ext: round trip differs"
    fi
done
}

if [[ $PART != 2 ]]; then part_1; fi
if [[ $PART != 1 ]]; then part_2; fi

echo
if (( FAILS )); then
    printf '\033[1;31m%d check(s) failed\033[0m\n' "$FAILS"; exit 1
fi
printf '\033[1;32mall smoke checks passed\033[0m\n'
