#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Check scripts/uninstall.sh on a system image in a temporary folder (--root):
# remove keeps settings and drop-ins, --dry-run changes nothing, --purge backs
# up then deletes settings, an install without a list is still found.
#
#   scripts/test-uninstall.sh build     # files from 'cmake --install build' (CI)
#   scripts/test-uninstall.sh           # a made-up install (no build needed)
set -euo pipefail

SRC="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-}"
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
FAILS=0
pass() { printf 'PASS %s\n' "$*"; }
fail() { printf 'FAIL %s\n' "$*"; FAILS=$((FAILS + 1)); }
U() { "$SRC/scripts/uninstall.sh" --root "$T/img" "$@" >"$T/out.txt" 2>&1 || { cat "$T/out.txt"; fail "uninstall.sh $* exited $?"; }; }
exists() { if [[ -e "$T/img$1" ]]; then pass "kept $1"; else fail "gone: $1"; fi; }
absent() { if [[ -e "$T/img$1" ]]; then fail "still there: $1"; else pass "removed $1"; fi; }

# make_image [nolist]: an installed Kestrel with settings, a user drop-in and
# things that are not Kestrel's in the same folders.
make_image() {
    rm -rf "$T/img"
    mkdir -p "$T/img"
    if [[ -n "$BUILD" ]]; then
        DESTDIR="$T/img" cmake --install "$BUILD" --prefix /usr/local >/dev/null
        sed "s|^$T/img||" "$BUILD/install_manifest.txt" >"$T/list"
    else
        for f in bin/kestreld bin/kestrel-play bin/kestrel-rife-engine lib/systemd/system/kestreld.service \
                 lib/systemd/system/kestrel-rife-engine.service lib/systemd/system/kestrel-shares.service \
                 lib/systemd/system/kestrel-ui.service lib/systemd/system/kestrel-kodi.service \
                 lib/udev/rules.d/60-kestrel.rules lib/kestrel/libkestrel-rife-ncnn.so \
                 share/kestrel/kestrel.json share/kestrel/ui/kestrel_ui/web/index.html \
                 share/doc/kestrel/README.md; do
            mkdir -p "$(dirname "$T/img/usr/local/$f")"; echo x >"$T/img/usr/local/$f"
            echo "/usr/local/$f" >>"$T/list"
        done
        chmod +x "$T/img/usr/local/bin/kestreld"
    fi
    # Written at run time: on no list.
    mkdir -p "$T/img/usr/local/share/kestrel/ui/kestrel_ui/__pycache__"
    echo x >"$T/img/usr/local/share/kestrel/ui/kestrel_ui/__pycache__/server.pyc"
    # Not Kestrel's.
    mkdir -p "$T/img/usr/local/bin" "$T/img/usr/local/lib/systemd/system"
    echo x >"$T/img/usr/local/bin/other-tool"
    echo x >"$T/img/usr/local/lib/systemd/system/other.service"
    # Settings, state, drop-ins, enable links, the udev copy.
    mkdir -p "$T/img/etc/kestrel" "$T/img/var/lib/kestrel/kodi/.kodi/userdata" \
             "$T/img/etc/systemd/system/kestreld.service.d" \
             "$T/img/etc/systemd/system/multi-user.target.wants" "$T/img/etc/udev/rules.d"
    echo '{"display":{"width":3840}}' >"$T/img/etc/kestrel/kestrel.json"
    mkdir -p "$T/img/var/cache/kestrel"
    echo x >"$T/img/var/cache/kestrel/shaders.cache"
    echo '{}' >"$T/img/var/lib/kestrel/auth.json"
    echo '<sources/>' >"$T/img/var/lib/kestrel/kodi/.kodi/userdata/sources.xml"
    printf '[Service]\nExecStart=\nExecStart=/usr/local/bin/kestreld --cpu-latency-us off\n' \
        >"$T/img/etc/systemd/system/kestreld.service.d/override.conf"
    ln -s /usr/local/lib/systemd/system/kestreld.service \
        "$T/img/etc/systemd/system/multi-user.target.wants/kestreld.service"
    echo x >"$T/img/etc/udev/rules.d/60-kestrel.rules"
    mkdir -p "$T/img/etc/polkit-1/rules.d"
    echo x >"$T/img/etc/polkit-1/rules.d/60-kestrel.rules"
    if [[ "${1:-}" != nolist ]]; then
        { echo "# prefix=/usr/local"; cat "$T/list"; } >"$T/img/var/lib/kestrel/source-install.txt"
    fi
    rm -f "$T/list"
}

echo "== --dry-run changes nothing"
make_image
before=$(cd "$T/img" && find . | sort | md5sum)
U --dry-run
after=$(cd "$T/img" && find . | sort | md5sum)
if [[ "$before" == "$after" ]]; then pass "dry run"; else fail "dry run changed files"; fi
if grep -q "would run: rm -f $T/img/usr/local/bin/kestreld" "$T/out.txt"; then pass "dry run lists the engine"; else fail "dry run output"; fi

echo "== remove (settings kept)"
U
absent /usr/local/bin/kestreld
absent /usr/local/bin/kestrel-play
absent /usr/local/bin/kestrel-rife-engine
absent /usr/local/lib/systemd/system/kestrel-rife-engine.service
absent /usr/local/lib/systemd/system/kestrel-shares.service
absent /usr/local/lib/systemd/system/kestreld.service
absent /usr/local/share/kestrel
absent /usr/local/lib/kestrel
absent /etc/udev/rules.d/60-kestrel.rules
absent /etc/polkit-1/rules.d/60-kestrel.rules
absent /etc/systemd/system/multi-user.target.wants/kestreld.service
absent /var/lib/kestrel/source-install.txt
absent /var/cache/kestrel
exists /usr/local/bin/other-tool
exists /usr/local/lib/systemd/system/other.service
exists /etc/kestrel/kestrel.json
exists /var/lib/kestrel/auth.json
exists /var/lib/kestrel/kodi/.kodi/userdata/sources.xml
exists /etc/systemd/system/kestreld.service.d/override.conf
if grep -q "cpu-latency-us off" "$T/out.txt"; then pass "drop-in shown"; else fail "drop-in not shown"; fi
if [[ -n "$BUILD" ]]; then
    left=$(cd "$T/img/usr/local" && find . -type f ! -name other-tool ! -name other.service)
    if [[ -z "$left" ]]; then pass "nothing of Kestrel left in /usr/local"; else fail "left: $left"; fi
fi

echo "== remove --remove-overrides"
make_image
U --remove-overrides
absent /etc/systemd/system/kestreld.service.d
exists /etc/kestrel/kestrel.json

echo "== remove without an install list (older install.sh)"
make_image nolist
U
absent /usr/local/bin/kestreld
absent /usr/local/share/kestrel
exists /usr/local/bin/other-tool
exists /etc/kestrel/kestrel.json

echo "== --purge"
make_image
U --purge
absent /etc/kestrel
absent /var/lib/kestrel
absent /etc/systemd/system/kestreld.service.d
absent /usr/local/bin/kestreld
exists /usr/local/bin/other-tool
backup=$(find "$T/img/root" -name 'kestrel-backup-*.tar.gz' 2>/dev/null | head -1)
if [[ -n "$backup" ]] && tar tzf "$backup" | grep -q '^etc/kestrel/kestrel.json$' &&
   tar tzf "$backup" | grep -q 'var/lib/kestrel/kodi/.kodi/userdata/sources.xml' &&
   tar tzf "$backup" | grep -q 'etc/systemd/system/kestreld.service.d/override.conf'; then
    pass "backup has settings, Kodi's profile and the drop-in"
else
    fail "backup missing or incomplete"
fi

echo "== --purge --no-backup"
make_image
U --purge --no-backup
absent /etc/kestrel
if ls "$T"/img/root/kestrel-backup-* >/dev/null 2>&1; then fail "backup made"; else pass "no backup"; fi

if [[ $FAILS -gt 0 ]]; then echo "$FAILS failed"; exit 1; fi
echo "all passed"
