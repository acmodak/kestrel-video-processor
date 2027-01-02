#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Remove a Kestrel built from source with scripts/install.sh. Settings stay
# unless --purge is given (like apt remove / apt purge for the packages).
#
#   sudo scripts/uninstall.sh                   # remove Kestrel, keep settings
#   sudo scripts/uninstall.sh --purge           # also delete settings (backed up first)
#   sudo scripts/uninstall.sh --reinstall       # start fresh, keep settings: clean build,
#                                               # test, remove, install again
#   scripts/update.sh --fresh                   # git pull, then --reinstall
#   scripts/uninstall.sh --dry-run              # show what would be done (no root needed)
#
# Options:
#   --purge             also delete /etc/kestrel and /var/lib/kestrel (settings, web
#                       login, profiles, LUTs, models, Kodi's profile and library).
#                       A backup goes to the home folder of the user who ran sudo
#   --no-backup         with --purge: no backup
#   --remove-overrides  also delete drop-ins made with 'systemctl edit kestrel*'
#                       (kept by default; --purge removes them too)
#   --reinstall [-- INSTALL_OPTIONS]
#                       remove build/, rebuild and test as the user who ran sudo,
#                       and only if that passes: uninstall (settings kept) and run
#                       install.sh. RIFE ncnn/TensorRT and DeckLink options of the
#                       old build are kept; more options go after --
#   --dry-run           print what would be done, change nothing
#   --root DIR          act on a system image under DIR (tests); no systemctl
#
# Network shares mounted from the web UI are unmounted (the list stays with the
# settings). Never touched: the NVIDIA driver, DeckLink driver, fstab, deps/ (the
# ncnn build), the kestrel user (it may own files elsewhere: 'userdel kestrel'),
# the desktop install.sh stopped ('systemctl enable --now display-manager').
# Installed from the .deb packages instead? Use apt remove / apt purge.
set -euo pipefail

SRC="$(cd "$(dirname "$0")/.." && pwd)"
PURGE=0
BACKUP=1
OVERRIDES=0
REINSTALL=0
DRY=0
R=""
INSTALL_ARGS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --purge) PURGE=1; shift ;;
        --no-backup) BACKUP=0; shift ;;
        --remove-overrides) OVERRIDES=1; shift ;;
        --reinstall) REINSTALL=1; shift ;;
        --dry-run) DRY=1; shift ;;
        --root) R="${2%/}"; shift 2 ;;
        --) shift; INSTALL_ARGS=("$@"); break ;;
        -h|--help) sed -n '3,31p' "$0"; exit 0 ;;
        *) echo "unknown option $1 (install.sh options go after --)" >&2; exit 1 ;;
    esac
done
if [[ $PURGE -eq 1 && $REINSTALL -eq 1 ]]; then
    echo "--purge and --reinstall together: run --purge, then install.sh" >&2; exit 1
fi
[[ $PURGE -eq 1 ]] && OVERRIDES=1

say() { printf '\n\033[1;36m==> %s\033[0m\n' "$*"; }
warn() { printf '\033[1;33m!! %s\033[0m\n' "$*"; }
# do CMD...: run, or print under --dry-run.
do_() { if [[ $DRY -eq 1 ]]; then echo "would run: $*"; else "$@"; fi; }
SYSTEMD=1
[[ -n "$R" || ! -d /run/systemd/system ]] && SYSTEMD=0
sysctl_() { if [[ $SYSTEMD -eq 1 ]]; then do_ systemctl "$@" || true; fi; }

if [[ $EUID -ne 0 && $DRY -eq 0 && -z "$R" ]]; then
    echo "run with sudo (or --dry-run to see what would be done)" >&2; exit 1
fi
if [[ -z "$R" ]] && command -v dpkg-query >/dev/null &&
   dpkg-query -W -f='${Status}' kestrel 2>/dev/null | grep -q 'ok installed'; then
    echo "Kestrel is installed from the package here: use 'sudo apt remove kestrel' (keeps settings)" >&2
    echo "or 'sudo apt purge kestrel' (docs/install.md). This script is for source installs." >&2
    exit 1
fi

MANIFEST="$R/var/lib/kestrel/source-install.txt"
UNITS=(kestreld kestrel-ui kestrel-kodi)

# ---- --reinstall: build and test first, so a failure leaves Kestrel running --
if [[ $REINSTALL -eq 1 ]]; then
    [[ -n "$R" ]] && { echo "--reinstall cannot be used with --root" >&2; exit 1; }
    CACHE="$SRC/build/CMakeCache.txt"
    cache() { sed -n "s/^$1:[A-Z]*=//p" "$CACHE" 2>/dev/null || true; }
    KEEP=()
    if [[ "$(cache KESTREL_WITH_NCNN)" == ON ]]; then KEEP+=(--ncnn); fi
    if [[ "$(cache KESTREL_WITH_TENSORRT)" == ON && -n "$(cache TENSORRT_DIR)" ]]; then
        KEEP+=(--tensorrt "$(cache TENSORRT_DIR)"); fi
    if [[ "$(cache KESTREL_WITH_DECKLINK)" == ON && -n "$(cache DECKLINK_SDK_DIR)" ]]; then
        KEEP+=(--decklink "$(cache DECKLINK_SDK_DIR)"); fi
    P=$(cache CMAKE_INSTALL_PREFIX)
    if [[ -n "$P" && "$P" != /usr/local ]]; then KEEP+=(--prefix "$P"); fi
    INSTALL_ARGS=("${KEEP[@]}" "${INSTALL_ARGS[@]}")
    say "Fresh build and tests (Kestrel keeps running until they pass)"
    echo "install options: ${INSTALL_ARGS[*]:-(none)}"
    do_ rm -rf "$SRC/build"
    # Run as root, install.sh builds and tests as the user who ran sudo.
    if [[ $DRY -eq 1 ]]; then
        echo "would run: $SRC/scripts/install.sh --build-only ${INSTALL_ARGS[*]}"
    elif ! "$SRC/scripts/install.sh" --build-only "${INSTALL_ARGS[@]}"; then
        warn "the fresh build or its tests failed: nothing was removed, Kestrel is as it was"
        exit 1
    fi
fi

# ---- what is installed ---------------------------------------------------------
FILES=()
if [[ -f "$MANIFEST" ]]; then
    PREFIX=$(sed -n 's/^# prefix=//p' "$MANIFEST")
    while IFS= read -r f; do
        [[ -z "$f" || "$f" == \#* ]] && continue
        FILES+=("$f")
    done <"$MANIFEST"
else
    # Installed before install.sh kept a list: the files it is known to install.
    PREFIX=""
    for p in /usr/local /usr; do
        if [[ -x "$R$p/bin/kestreld" ]]; then PREFIX=$p; break; fi
    done
    PREFIX=${PREFIX:-/usr/local}
    if [[ "$PREFIX" == /usr ]]; then warn "Kestrel found in /usr with no install list: removing the known files there"; fi
    FILES=("$PREFIX/bin/kestreld" "$PREFIX/bin/kestrel-play" "$PREFIX/bin/kestrel-rife-engine"
           "$PREFIX"/lib/systemd/system/{kestreld,kestrel-ui,kestrel-kodi,kestrel-rife-engine,kestrel-shares}.service
           "$PREFIX/lib/udev/rules.d/60-kestrel.rules" "$PREFIX/share/polkit-1/rules.d/60-kestrel.rules")
fi
PREFIX=${PREFIX:-/usr/local}
# Kestrel's own folders: everything in them is Kestrel's (also __pycache__ the
# web UI writes at run time, which no list has).
DIRS=("$PREFIX/share/kestrel" "$PREFIX/lib/kestrel" "$PREFIX/share/doc/kestrel"
      "$PREFIX/share/doc/kestrel-ncnn" "$PREFIX/share/doc/kestrel-tensorrt")
# install.sh writes these outside the list; older versions used the others.
EXTRA=(/etc/udev/rules.d/60-kestrel.rules /etc/polkit-1/rules.d/60-kestrel.rules
       /etc/systemd/system/kestreld.service /etc/systemd/system/kestrel-ui.service
       /etc/systemd/system/kestrel-kodi.service
       /etc/systemd/system/kestrel-rife-engine.service /usr/local/sbin/kestrel-rife-engine
       /etc/systemd/system/multi-user.target.wants/kestrel-rife-engine.service)
LEGACY_DIRS=(/opt/kestrel)
WANTS=()
for u in "${UNITS[@]}"; do WANTS+=("/etc/systemd/system/multi-user.target.wants/$u.service"); done
DROPINS=()
for u in "${UNITS[@]}"; do
    if [[ -d "$R/etc/systemd/system/$u.service.d" ]]; then DROPINS+=("/etc/systemd/system/$u.service.d"); fi
done

# ---- stop ------------------------------------------------------------------------
# Remember what was switched on: install.sh enables only kestreld and
# kestrel-ui, so --reinstall turns the rest (kestrel-kodi) back on itself.
WAS_ENABLED=()
if [[ $SYSTEMD -eq 1 ]]; then
    for u in "${UNITS[@]}"; do
        if systemctl is-enabled --quiet "$u" 2>/dev/null; then WAS_ENABLED+=("$u"); fi
    done
fi
say "Stopping Kestrel"
for u in kestrel-kodi kestrel-ui kestreld; do
    sysctl_ disable --now "$u" 2>/dev/null
done
if [[ $SYSTEMD -eq 1 && -f "$PREFIX/share/kestrel/ui/kestrel_ui/mount_shares.py" ]]; then
    do_ env PYTHONDONTWRITEBYTECODE=1 PYTHONPATH="$PREFIX/share/kestrel/ui" \
        python3 -m kestrel_ui.mount_shares --clear || warn "network shares are still mounted under /mnt/kestrel"
    sysctl_ stop kestrel-shares
fi

# ---- back up (purge) -----------------------------------------------------------
if [[ $PURGE -eq 1 && $BACKUP -eq 1 ]]; then
    HOME_DIR=$(getent passwd "${SUDO_USER:-root}" | cut -d: -f6)
    HOME_DIR=${HOME_DIR:-/root}
    [[ -n "$R" ]] && HOME_DIR="$R/root"
    OUT="$HOME_DIR/kestrel-backup-$(date +%Y%m%d-%H%M%S).tar.gz"
    PARTS=()
    for p in etc/kestrel var/lib/kestrel "${DROPINS[@]#/}"; do
        if [[ -e "$R/$p" ]]; then PARTS+=("$p"); fi
    done
    if [[ ${#PARTS[@]} -gt 0 ]]; then
        say "Backing up settings to $OUT"
        do_ mkdir -p "$HOME_DIR"
        # Passwords (network shares, projector) are in there.
        do_ install -m 600 /dev/null "$OUT"
        do_ tar czf "$OUT" -C "${R:-/}" "${PARTS[@]}"
        if [[ $DRY -eq 0 && -n "${SUDO_USER:-}" && -z "$R" ]]; then chown "$SUDO_USER": "$OUT"; fi
        echo "restore: sudo tar xzf $OUT -C /"
    fi
fi

# ---- remove ----------------------------------------------------------------------
say "Removing Kestrel from $PREFIX"
n=0
for f in "${FILES[@]}" "${EXTRA[@]}" "${WANTS[@]}"; do
    if [[ -e "$R$f" || -L "$R$f" ]]; then
        do_ rm -f "$R$f"; n=$((n + 1))
    fi
done
for d in "${DIRS[@]}" "${LEGACY_DIRS[@]}"; do
    if [[ -d "$R$d" ]]; then do_ rm -rf "$R$d"; n=$((n + 1)); fi
done
echo "$n files and folders removed"
# Folders the install list made that are now empty (never above PREFIX).
for f in "${FILES[@]}"; do
    d=$(dirname "$f")
    while [[ "$d" == "$PREFIX"/* ]] && [[ -d "$R$d" ]] && [[ -z "$(ls -A "$R$d")" ]]; do
        do_ rmdir "$R$d"
        [[ $DRY -eq 1 ]] && break
        d=$(dirname "$d")
    done
done

if [[ ${#DROPINS[@]} -gt 0 ]]; then
    if [[ $OVERRIDES -eq 1 ]]; then
        echo "removing your systemctl edit drop-ins: ${DROPINS[*]}"
        for d in "${DROPINS[@]}"; do do_ rm -rf "$R$d"; done
    else
        warn "kept your systemctl edit drop-ins (they apply again after a reinstall):"
        for d in "${DROPINS[@]}"; do
            echo "   $d:"
            for f in "$R$d"/*; do if [[ -f "$f" ]]; then sed 's/^/      /' "$f"; fi; done
        done
        echo "   remove them with --remove-overrides, or: sudo rm -r ${DROPINS[*]}"
    fi
fi

if [[ $PURGE -eq 1 ]]; then
    say "Deleting settings"
    for d in /etc/kestrel /var/lib/kestrel; do
        if [[ -e "$R$d" ]]; then do_ rm -rf "$R$d"; fi
    done
else
    do_ rm -f "$MANIFEST"
    if [[ -f "$R/etc/kestrel/kestrel.json" ]]; then echo "settings kept: /etc/kestrel/kestrel.json"; fi
    if [[ -d "$R/var/lib/kestrel" ]]; then
        echo "kept: /var/lib/kestrel (web login, profiles, LUTs, models, Kodi's profile)"
    fi
fi

# Only built shaders: made again when needed.
if [[ -d "$R/var/cache/kestrel" ]]; then do_ rm -rf "$R/var/cache/kestrel"; fi

sysctl_ daemon-reload
if [[ -z "$R" && $DRY -eq 0 ]]; then
    udevadm control --reload 2>/dev/null || true
fi

if [[ $REINSTALL -eq 1 ]]; then
    say "Installing again"
    if [[ $DRY -eq 1 ]]; then
        echo "would run: $SRC/scripts/install.sh ${INSTALL_ARGS[*]}"
        exit 0
    fi
    status=0
    "$SRC/scripts/install.sh" "${INSTALL_ARGS[@]}" || status=$?
    for u in "${WAS_ENABLED[@]}"; do
        if [[ $u != kestreld && $u != kestrel-ui ]]; then
            echo "switching $u back on (it was before)"
            systemctl enable --now "$u" || status=1
        fi
    done
    exit $status
fi

say "Kestrel removed"
if [[ $PURGE -eq 0 ]]; then echo "install again with: sudo scripts/install.sh (settings are used as they are)"; fi
for u in "${WAS_ENABLED[@]}"; do
    if [[ $u == kestrel-kodi ]]; then echo "Kodi was on: after installing, sudo systemctl enable --now kestrel-kodi"; fi
done
if [[ $SYSTEMD -eq 1 ]] && systemctl cat display-manager >/dev/null 2>&1 &&
   ! systemctl is-enabled --quiet display-manager 2>/dev/null; then
    echo "the desktop is off (install.sh stopped it): sudo systemctl enable --now display-manager"
fi
exit 0
