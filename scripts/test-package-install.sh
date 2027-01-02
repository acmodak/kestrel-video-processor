#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Install Kestrel's .deb packages, check the result, then purge them.
# Run as root on a clean Ubuntu 24.04 or 26.04 system or container (CI does), so the
# packages' own dependencies are what makes it work.
#
#   scripts/test-package-install.sh DIR_WITH_DEBS
#
# A software Vulkan driver (mesa-vulkan-drivers) is installed for the engine run.
set -euo pipefail

DEBS="$(cd "${1:?directory with the .deb files}" && pwd)"
FAILS=0
pass() { printf 'PASS %s\n' "$*"; }
fail() { printf 'FAIL %s\n' "$*"; FAILS=$((FAILS + 1)); }
as_kestrel() { runuser -u kestrel -- "$@"; }

export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq mesa-vulkan-drivers curl >/dev/null

echo "== install"
apt-get install -y -qq "$DEBS"/kestrel_*.deb "$DEBS"/kestrel-tensorrt_*.deb "$DEBS"/kestrel-ncnn_*.deb
dpkg -s kestrel kestrel-tensorrt kestrel-ncnn | grep -E '^(Package|Version|Status):'

echo "== files and user"
for f in /usr/bin/kestreld /usr/bin/kestrel-play /usr/bin/kestrel-update /usr/bin/kestrel-rife-engine \
         /usr/lib/systemd/system/kestrel-rife-engine.service /usr/lib/systemd/system/kestrel-shares.service \
         /usr/lib/kestrel/libkestrel-rife-trt-10-12.so /usr/lib/kestrel/libkestrel-rife-trt-11-13.so \
         /usr/lib/kestrel/libkestrel-rife-ncnn.so /usr/share/doc/kestrel-ncnn/copyright \
         /usr/share/kestrel/tools/export_rife_ncnn.py \
         /usr/lib/systemd/system/kestreld.service /usr/lib/systemd/system/kestrel-ui.service \
         /usr/share/kestrel/ui/kestrel_ui/web/index.html /usr/share/kestrel/kodi/playercorefactory.xml \
         /usr/lib/systemd/system/kestrel-kodi.service /usr/share/kestrel/kodi/sway.conf \
         /usr/share/kestrel/tools/export_rife_onnx.py /usr/share/polkit-1/rules.d/60-kestrel.rules /etc/kestrel/kestrel.json /usr/share/doc/kestrel/copyright; do
    [[ -e "$f" ]] || fail "missing $f"
done
grep -q "Tencent" /usr/share/doc/kestrel-ncnn/copyright && pass "ncnn licence shipped" || fail "ncnn licence missing"
grep -q "contains libplacebo" /usr/share/doc/kestrel/copyright && pass "libplacebo licence shipped" || fail "libplacebo licence missing"
C=/usr/share/doc/kestrel/copyright
grep -q "contains FFmpeg" $C && grep -q "NVIDIA Corporation" $C && pass "FFmpeg licence shipped" || fail "FFmpeg licence missing"
grep -q "Meta Platforms" $C && grep -q "Niels Lohmann" $C && pass "React and JSON licences shipped" || fail "React or JSON licence missing"
for p in kestrel kestrel-tensorrt kestrel-ncnn; do
    grep -q "Additional permission under GNU GPL" /usr/share/doc/$p/copyright && pass "$p: linking permission shipped" \
        || fail "$p: linking permission missing"
done
# Ubuntu's FFmpeg has GPL parts, which must not run in one process with the
# DeckLink and NVIDIA libraries (scripts/build-ffmpeg.sh). ldd: also indirectly.
if ldd /usr/bin/kestreld | grep -E "lib(av(codec|format|util|filter)|swresample|swscale|postproc|x264|x265)\.so"; then
    fail "kestreld loads the system's FFmpeg"
else
    pass "FFmpeg is built in (LGPL)"
fi
getent passwd kestrel >/dev/null && pass "kestrel user" || fail "no kestrel user"
[[ "$(stat -c %U /etc/kestrel/kestrel.json)" == kestrel ]] && pass "settings owned by kestrel" || fail "settings owner"
grep -q "ExecStart=/usr/bin/kestreld" /usr/lib/systemd/system/kestreld.service && pass "unit points at /usr/bin" || fail "unit path"
grep -q "/usr/bin/kestrel-play" /usr/share/kestrel/kodi/playercorefactory.xml && pass "Kodi file points at /usr/bin" || fail "Kodi path"

echo "== engine"
v=$(kestreld --version); echo "$v"
[[ "$v" == *"capture: DeckLink"* ]] && pass "built with capture" || fail "no capture support"
log=$(mktemp)
if as_kestrel kestreld -c /etc/kestrel/kestrel.json --socket '' -i testpattern -o null -n 24 \
        -s '{"display":{"width":640,"height":360},"interp":{"enabled":true,"flow_backend":"tensorrt","model_path":"/none.engine"}}' >"$log" 2>&1; then
    grep -q "done: 24 presented" "$log" && pass "engine ran as the kestrel user" || fail "engine counters"
    grep -q "libnvinfer.so" "$log" && pass "RIFE plugin found; missing TensorRT explained" || fail "plugin message"
    grep "flow" "$log" | head -2
else
    fail "engine failed"; tail -20 "$log"
fi

# The ncnn plugin loads (it needs nothing from NVIDIA) and explains a missing model.
if as_kestrel kestreld -c /etc/kestrel/kestrel.json --socket '' -i testpattern -o null -n 12 \
        -s '{"display":{"width":640,"height":360},"interp":{"enabled":true,"flow_backend":"ncnn","ncnn_model_path":"/none.ncnn.param"}}' >"$log" 2>&1; then
    grep -q "cannot read model /none.ncnn.param" "$log" && pass "ncnn plugin loads; missing model explained" \
        || { fail "ncnn plugin message"; grep -E "flow|ncnn" "$log" | head -3; }
else
    fail "engine failed (ncnn)"; tail -20 "$log"
fi

echo "== web UI"
(cd /usr/share/kestrel/ui && PYTHONDONTWRITEBYTECODE=1 as_kestrel timeout 8 python3 -m kestrel_ui \
    --socket /run/none.sock --port 18080 --profiles /var/lib/kestrel/profiles >/dev/null 2>&1 &)
ok=0
for _ in $(seq 20); do
    if curl -sf http://127.0.0.1:18080/ | grep -q "<title>Kestrel"; then ok=1; break; fi
    sleep 0.3
done
[[ $ok == 1 ]] && pass "web UI serves its page" || fail "web UI"
kestrel-play --help >/dev/null && pass "kestrel-play runs" || fail "kestrel-play"

out=$(as_kestrel kestrel-rife-engine 2>&1) && [[ "$out" == *"no TensorRT engine in the settings"* ]] \
    && pass "kestrel-rife-engine runs; nothing to do" || fail "kestrel-rife-engine: $out"

echo "== purge"
apt-get purge -y -qq kestrel-ncnn kestrel-tensorrt kestrel
for d in /etc/kestrel /var/lib/kestrel /usr/share/kestrel /usr/lib/kestrel /usr/bin/kestreld; do
    [[ -e "$d" ]] && fail "left behind: $d"
done
[[ $FAILS == 0 ]] && pass "purge removed everything" || true

echo
if [[ $FAILS -gt 0 ]]; then echo "$FAILS check(s) failed"; exit 1; fi
echo "package install test passed"
