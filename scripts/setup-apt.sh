#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Set up Kestrel's apt repository on this box (Ubuntu 24.04 or 26.04, x86-64).
#
#   sudo bash setup-apt.sh                # releases only
#   sudo bash setup-apt.sh --test         # test builds too (all there is until 0.1.0)
#   sudo scripts/setup-apt.sh --test --switch
#                    # from a checkout, on a box where scripts/install.sh was used:
#                    # move it to the packages. Settings, profiles, LUTs and models stay.
#
# Adds two files: /usr/share/keyrings/kestrel-archive-keyring.gpg (the key; used
# for this repository only) and /etc/apt/sources.list.d/kestrel.sources.
# Remove both to undo it.
set -euo pipefail
URL="${KESTREL_APT_URL:-https://acmodak.github.io/kestrel-video-processor}"
KEYRING=/usr/share/keyrings/kestrel-archive-keyring.gpg
SOURCES=/etc/apt/sources.list.d/kestrel.sources
CHANNEL=stable
SWITCH=0
for a in "$@"; do
    case "$a" in
        --test) CHANNEL=test ;;
        --stable) CHANNEL=stable ;;
        --switch) SWITCH=1 ;;
        -h|--help) sed -n '3,16p' "$0"; exit 0 ;;
        *) echo "unknown option $a" >&2; exit 1 ;;
    esac
done
[[ $EUID -eq 0 ]] || { echo "run with sudo" >&2; exit 1; }
HERE="$(cd "$(dirname "${BASH_SOURCE[0]:-.}")" && pwd)"
if [[ $SWITCH -eq 1 && ! -x "$HERE/uninstall.sh" ]]; then
    echo "--switch needs scripts/uninstall.sh: run this from the Kestrel checkout" >&2; exit 1
fi

. /etc/os-release
case "${ID:-}:${VERSION_ID:-}" in
    ubuntu:24.04) CODE=noble ;;
    ubuntu:26.04) CODE=resolute ;;
    *) echo "there are packages for Ubuntu 24.04 and 26.04 only; this is ${PRETTY_NAME:-unknown}." >&2
       echo "Build from source instead: docs/build.md" >&2; exit 1 ;;
esac
[[ "$(dpkg --print-architecture)" == amd64 ]] || { echo "there are packages for x86-64 only (docs/install.md, ARM boards)" >&2; exit 1; }

FROM_SOURCE=0
if [[ -e /var/lib/kestrel/source-install.txt || -x /usr/local/bin/kestreld ]] &&
   ! dpkg-query -W -f='${Status}' kestrel 2>/dev/null | grep -q 'ok installed'; then
    FROM_SOURCE=1
fi

command -v curl >/dev/null && command -v gpg >/dev/null || { apt-get update -qq; apt-get install -y -qq curl gpg ca-certificates; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
curl -fsSL --retry 3 -o "$tmp/key.gpg" "$URL/kestrel-archive-keyring.gpg" ||
    { echo "cannot fetch the key from $URL" >&2; exit 1; }
fpr=$(GNUPGHOME="$tmp" gpg --batch --show-keys --with-colons "$tmp/key.gpg" 2>/dev/null | sed -n 's/^fpr:*\([0-9A-F]*\):/\1/p' | head -1)
[[ -n "$fpr" ]] || { echo "$URL/kestrel-archive-keyring.gpg is not a key" >&2; exit 1; }
install -D -m 644 "$tmp/key.gpg" "$KEYRING"
cat >"$SOURCES" <<SRC
# Kestrel video processor. Channel: $CODE-stable (releases) or $CODE-test
# (test builds too); "sudo kestrel-update channel stable|test" changes it.
Types: deb
URIs: $URL
Suites: $CODE-$CHANNEL
Components: main
Architectures: amd64
Signed-By: $KEYRING
SRC
chmod 644 "$SOURCES"
echo "Repository added: $URL ($CODE-$CHANNEL)"
echo "Signing key: $fpr"
apt-get update -qq
if [[ -z "$(apt-cache madison kestrel)" ]]; then
    echo "There is nothing in this channel yet. Test builds: run this again with --test." >&2
    exit 1
fi

if [[ $SWITCH -eq 0 ]]; then
    if [[ $FROM_SOURCE -eq 1 ]]; then
        echo
        echo "Kestrel is installed from source here. To move to the packages, from the checkout:"
        echo "  sudo scripts/setup-apt.sh --$CHANNEL --switch"
    else
        echo
        echo "Now: sudo apt install kestrel     (docs/install.md has the rest)"
    fi
    exit 0
fi
if [[ $FROM_SOURCE -eq 0 ]]; then echo "no Kestrel from source here: nothing to switch"; exit 0; fi

# ---- from source to packages -----------------------------------------------------
OLD_PREFIX=$(sed -n 's/^# prefix=//p' /var/lib/kestrel/source-install.txt 2>/dev/null || true)
OLD_PREFIX="${OLD_PREFIX:-/usr/local}"
PKGS=(kestrel)
if [[ -f "$OLD_PREFIX/lib/kestrel/libkestrel-rife-trt.so" ]]; then PKGS+=(kestrel-tensorrt); fi
if [[ -f "$OLD_PREFIX/lib/kestrel/libkestrel-rife-ncnn.so" ]]; then PKGS+=(kestrel-ncnn); fi
UNITS=(); UP=()
if [[ -d /run/systemd/system ]]; then
    for u in kestreld kestrel-ui kestrel-kodi; do
        if systemctl is-enabled --quiet "$u" 2>/dev/null; then UNITS+=("$u"); fi
        if systemctl is-active --quiet "$u" 2>/dev/null; then UP+=("$u"); fi
    done
fi
echo
echo "Moving to the packages: ${PKGS[*]}"
echo "Switched on now: ${UNITS[*]:-none}; running: ${UP[*]:-none}"
# Everything is fetched before anything is removed.
if ! apt-get install -y -qq --download-only "${PKGS[@]}"; then
    echo "download failed: nothing was removed, Kestrel is as it was" >&2; exit 1
fi
"$HERE/uninstall.sh"
if ! apt-get install -y "${PKGS[@]}"; then
    echo "the packages did not install. Settings are safe; to put the source build back:" >&2
    echo "  sudo scripts/install.sh   (with the options you used before)" >&2
    exit 1
fi
# Kodi keeps its own copy of the player file from its first start, with the old
# place of kestrel-play in it: films would no longer start. As the kestrel user,
# who owns that folder.
XML=/var/lib/kestrel/kodi/.kodi/userdata/playercorefactory.xml
OLD="${OLD_PREFIX:-/usr/local}/bin/kestrel-play"
if [[ "$OLD" != /usr/bin/kestrel-play && -f "$XML" ]] && grep -qF "$OLD" "$XML"; then
    runuser -u kestrel -- sed -i "s#$OLD#/usr/bin/kestrel-play#g" "$XML"
    echo "Kodi's player file now points at /usr/bin/kestrel-play"
fi
for h in /home/*/.kodi/userdata/playercorefactory.xml; do
    if [[ -f "$h" ]] && grep -qF "$OLD" "$h"; then
        echo "note: $h still names $OLD: change it to /usr/bin/kestrel-play"
    fi
done
# (The -ne tests keep an empty list from reaching systemctl.)
if [[ ${#UNITS[@]} -ne 0 ]]; then systemctl enable "${UNITS[@]}"; fi
if [[ ${#UP[@]} -ne 0 ]]; then systemctl start "${UP[@]}"; sleep 3; systemctl --no-pager --lines=3 status "${UP[@]}" || true; fi
echo
kestreld --version
echo "Moved. From now on: sudo kestrel-update install"
