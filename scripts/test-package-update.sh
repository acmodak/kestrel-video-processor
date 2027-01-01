#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Try the whole update path with real packages: make a signed repository, set a
# box up from it, update, meet a broken version, go back, undo.
# Run as root on a clean Ubuntu 24.04 or 26.04 container (CI does); needs no GPU.
#
#   scripts/test-package-update.sh DIR_WITH_DEBS
#
# A container has no systemd, so a small stand-in for systemctl (below) runs the
# real engine and web UI as the kestrel user.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEBS="$(cd "${1:?directory with the .deb files}" && pwd)"
if [[ -d /run/systemd/system ]]; then echo "this box runs systemd: use a clean container" >&2; exit 1; fi
FAILS=0
pass() { printf 'PASS %s\n' "$*"; }
fail() { printf 'FAIL %s\n' "$*"; FAILS=$((FAILS + 1)); }
check() { local what=$1; shift; if "$@" >/dev/null 2>&1; then pass "$what"; else fail "$what"; fi; }
T=$(mktemp -d); chmod 755 "$T"
export GNUPGHOME="$T/gpg"; mkdir -m 700 "$GNUPGHOME"
WEB=""
cleanup() { [[ -n "$WEB" ]] && kill "$WEB" 2>/dev/null; systemctl stop kestrel-ui kestreld 2>/dev/null; gpgconf --kill all 2>/dev/null; rm -rf "$T" /run/systemd/system; }
trap cleanup EXIT

export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq mesa-vulkan-drivers curl gpg gpgv apt-utils dpkg-dev python3 procps >/dev/null

echo "== packages: the real ones, a newer version, and a broken one"
BASE=$(dpkg-deb -f "$(ls "$DEBS"/kestrel_*.deb | head -1)" Version)
UB="+ubuntu${BASE##*+ubuntu}"
V1="0.0.1~alpha20260101.100000.fffffff$UB"   # commit ids in the "wrong" order on purpose
V2="0.0.1~alpha20260101.110000.aaaaaaa$UB"
V3="0.0.1~alpha20260101.120000.0000000$UB"
mkdir -p "$T"/{v1,v2,v3,out}
# The version is also compiled into kestreld, so that says it through a wrapper.
remake() { # VERSION DIR [broken]
    local d deb
    for deb in "$DEBS"/*.deb; do
        d="$T/x"; rm -rf "$d"; dpkg-deb -R "$deb" "$d"
        sed -i -e "s/^Version: .*/Version: $1/" -e "s/kestrel (= [^)]*)/kestrel (= $1)/" "$d/DEBIAN/control"
        if [[ -e "$d/usr/bin/kestreld" ]]; then
            install -D "$d/usr/bin/kestreld" "$d/usr/lib/kestrel/kestreld.real"
            { echo '#!/bin/bash'
              echo "if [[ \"\$1\" == --version ]]; then echo 'kestreld $1 (capture: DeckLink, V4L2)'; exit 0; fi"
              if [[ "${3:-}" == broken ]]; then echo 'sleep 1; exit 1'; fi
              echo 'exec /usr/lib/kestrel/kestreld.real "$@"'; } >"$d/usr/bin/kestreld"
        fi
        dpkg-deb --root-owner-group -b "$d" "$T/$2/$(dpkg-deb -f "$deb" Package).deb" >/dev/null
    done
}
remake "$V1" v1; remake "$V2" v2; remake "$V3" v3 broken

echo "== repository"
bash "$ROOT/scripts/make-apt-key.sh" "$T/key.asc" >/dev/null
gpg --batch --quiet --import "$T/key.asc"
KEY=$(gpg --batch --with-colons --list-secret-keys | sed -n 's/^fpr:*\([0-9A-F]*\):/\1/p' | head -1)
publish() { # DIR...: the repository with the packages of these folders
    local d f; rm -rf "$T/in" "$T/new"; mkdir -p "$T/in"
    for d in "$@"; do for f in "$T/$d"/*.deb; do cp "$f" "$T/in/$d-$(basename "$f")"; done; done
    "$ROOT/scripts/build-apt-repo.sh" "$T/in" "$T/new" "$KEY" >"$T/repo.log" 2>&1 || { cat "$T/repo.log"; exit 1; }
    rm -rf "$T/out"; mv "$T/new" "$T/out"
}
publish v1
PORT=18099
mkdir -p "$T/empty"
(cd "$T/empty" && exec python3 -c "
import functools, http.server
h = functools.partial(http.server.SimpleHTTPRequestHandler, directory='$T/out')
h.func.log_message = lambda *a: None
http.server.ThreadingHTTPServer(('127.0.0.1', $PORT), h).serve_forever()") &
WEB=$!
for _ in $(seq 50); do curl -sf "http://127.0.0.1:$PORT/" >/dev/null && break; sleep 0.1; done
export KESTREL_APT_URL="http://127.0.0.1:$PORT"
if bash "$T/out/setup-apt.sh" >"$T/log" 2>&1; then fail "stable should be empty"; else check "stable channel is empty before the first release" grep -q "nothing in this channel" "$T/log"; fi
check "set-up script adds the test channel" bash "$T/out/setup-apt.sh" --test

echo "== first install"
mapfile -t PKGS < <(for f in "$DEBS"/*.deb; do dpkg-deb -f "$f" Package; done | sort -u)
apt-get install -y -qq "${PKGS[@]}" >/dev/null
[[ "$(dpkg-query -W -f='${Version}' kestrel)" == "$V1" ]] && pass "installed from the repository" || fail "version"

# systemctl for Kestrel's three units: start, stop, restart, try-restart, show.
# In place of the real one, if there is any: apt gives package scripts only /usr/bin.
rm -f /usr/bin/systemctl
cat >/usr/bin/systemctl <<'SH'
#!/bin/bash
verb=$1; shift; units=(); for a in "$@"; do case $a in -*|ActiveState*) ;; *) units+=("${a%.service}") ;; esac; done
alive() { [[ -f /run/fake-$1.pid ]] && kill -0 "$(cat /run/fake-$1.pid)" 2>/dev/null; }
stop() { if alive "$1"; then kill "$(cat /run/fake-$1.pid)"; for _ in $(seq 50); do alive "$1" || break; sleep 0.1; done; fi; rm -f "/run/fake-$1.pid"; }
start() {
    case $1 in
    kestreld) install -d -o kestrel -g kestrel -m 750 /run/kestrel /var/cache/kestrel
              cmd="cd /; exec /usr/bin/kestreld -c /etc/kestrel/kestrel.json --socket /run/kestrel/kestreld.sock --no-realtime" ;;
    kestrel-ui) cmd="cd /usr/share/kestrel/ui; exec /usr/bin/python3 -B -m kestrel_ui --socket /run/kestrel/kestreld.sock --port 8080 --profiles /var/lib/kestrel/profiles" ;;
    *) return ;;
    esac
    setsid setpriv --reuid kestrel --regid kestrel --init-groups bash -c "$cmd" </dev/null >>"/tmp/fake-$1.log" 2>&1 &
    echo $! >"/run/fake-$1.pid"
}
for u in "${units[@]}"; do
    case $verb in
    start) alive "$u" || start "$u" ;;
    stop) stop "$u" ;;
    restart) stop "$u"; start "$u" ;;
    try-restart) if alive "$u"; then stop "$u"; start "$u"; fi ;;
    show) if alive "$u"; then echo "ActiveState=active"; echo "MainPID=$(cat "/run/fake-$u.pid")"; else echo ActiveState=failed; echo MainPID=0; fi ;;
    esac
done
exit 0
SH
chmod 755 /usr/bin/systemctl
mkdir -p /run/systemd/system
python3 - <<'PY'
import json
p = "/etc/kestrel/kestrel.json"
s = json.load(open(p))
s.setdefault("output", {})["sink"] = "null-paced"   # no display here
s.setdefault("input", {})["source"] = "idle"
s.setdefault("display", {}).update(width=640, height=360)
json.dump(s, open(p, "w"))
PY
sum=$(sha256sum </etc/kestrel/kestrel.json)
systemctl start kestreld kestrel-ui
for _ in $(seq 60); do curl -s -o /dev/null http://127.0.0.1:8080/ && [[ -S /run/kestrel/kestreld.sock ]] && break; sleep 0.5; done
version() { dpkg-query -W -f='${Version}' "$1"; }
running() { [[ -n "$(python3 -c "
import json, socket
s = socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect('/run/kestrel/kestreld.sock'); s.sendall(b'{\"cmd\":\"status\"}\n')
b = b''
while b'\n' not in b: b += s.recv(65536)
print(json.loads(b)['status']['output']['gpu'])")" ]]; }
check "engine and web UI are up" running

echo "== update"
publish v1 v2
check "a newer version is offered" bash -c "kestrel-update check | grep -F 'Newest:    $V2'"
if kestrel-update install >"$T/log" 2>&1; then pass "update"; else fail "update"; cat "$T/log"; tail -5 /tmp/fake-kestreld.log; fi
for p in "${PKGS[@]}"; do [[ "$(version "$p")" == "$V2" ]] && pass "$p is the new version" || fail "$p after the update"; done
check "engine runs after the update" running
check "kestrel can be held against apt upgrade" apt-mark hold "${PKGS[@]}"
check "nothing more to do" bash -c "kestrel-update install | grep -q 'Up to date'"

echo "== a broken version"
apt-get clean
publish v1 v2 v3
code=0; kestrel-update install >"$T/log" 2>&1 || code=$?
cat "$T/log"
[[ $code == 2 && "$(version kestrel)" == "$V2" ]] && pass "went back by itself" || fail "going back (exit $code, $(version kestrel))"
check "engine runs again" running
code=0; kestrel-update install >"$T/log" 2>&1 || code=$?
[[ $code == 1 ]] && grep -q "was tried and taken back" "$T/log" && pass "the broken version is not tried again by itself" || fail "retry"
check "status says what happened" bash -c "kestrel-update | grep -q 'was taken back'"

[[ "$(apt-mark showhold | sort | tr '\n' ' ')" == "$(printf '%s ' "${PKGS[@]}")" ]] && pass "still held" || fail "hold: $(apt-mark showhold)"

echo "== undo, without the repository"
check "an older version can be chosen" kestrel-update install "$V1"
mv "$T/out" "$T/away"; mkdir "$T/out"
apt-get clean    # else apt finds them in its own cache (/var/cache/apt), which is not kept for long
if kestrel-update undo >"$T/log" 2>&1; then pass "undo from the kept copy"; else fail "undo"; cat "$T/log"; fi
rmdir "$T/out"; mv "$T/away" "$T/out"
[[ "$(version kestrel)" == "$V2" ]] && pass "back to the version before" || fail "version after undo"
check "engine runs after undo" running
[[ "$(sha256sum </etc/kestrel/kestrel.json)" == "$sum" ]] && pass "settings untouched" || fail "settings changed"

echo "== a changed repository"
. /etc/os-release
S=$([[ $VERSION_ID == 24.04 ]] && echo noble || echo resolute)
sed -i "s/^Date:.*/Date: Fri, 01 Jan 2027 00:00:00 UTC/" "$T/out/dists/$S-test/InRelease"
rm -f "$T/out/dists/$S-test/Release" "$T/out/dists/$S-test/Release.gpg"
if kestrel-update check >"$T/log" 2>&1; then fail "a changed list was accepted"; else check "refused: the signature does not match" grep -qi "BADSIG\|signature\|not signed" "$T/log"; fi

systemctl stop kestrel-ui kestreld
apt-mark unhold "${PKGS[@]}" >/dev/null
apt-get purge -y -qq "${PKGS[@]}" >/dev/null
[[ ! -e /var/lib/kestrel-update ]] && pass "purge removes the kept copies" || fail "left: /var/lib/kestrel-update"
echo
if [[ $FAILS -gt 0 ]]; then echo "$FAILS check(s) failed"; exit 1; fi
echo "package update test passed"
