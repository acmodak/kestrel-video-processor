#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Let an agent session on the box (Claude Code over SSH) use sudo without a
# password for a while, e.g. while it investigates a problem. You run this
# with your own password; the grant then ends on its own.
#
#   scripts/agent-sudo.sh 2h        # grant for 2 hours (30min, 90min, 4h, ...)
#   scripts/agent-sudo.sh status    # is there a grant, and when does it end
#   scripts/agent-sudo.sh off       # end it now
#
# The grant is for the user who runs this (not root), and it is full root:
# keep windows short. It always ends: at the time given, with "off", or at
# the next reboot.
#
# How: the grant is one rule, /etc/sudoers.d/zz-agent-sudo (checked with
# visudo first). A systemd timer deletes it at the end, and
# /etc/tmpfiles.d/agent-sudo.conf has systemd-tmpfiles delete it at every
# boot. Works with sudo and with sudo-rs (Ubuntu 26.04's default).
set -euo pipefail

DIR=/etc/sudoers.d
RULE=$DIR/zz-agent-sudo
TMPFILES=/etc/tmpfiles.d/agent-sudo.conf
UNIT=agent-sudo-expire

die() { echo "agent-sudo: $*" >&2; exit 1; }

usage() {
    sed -n '3,18p' "$0" | sed 's/^# \{0,1\}//'
    exit "${1:-0}"
}

arg=${1:-}
case "$arg" in
    -h | --help) usage ;;
    "") usage 1 ;;
esac

# Who gets the grant: you (sudo passes on who ran it as SUDO_USER).
if [[ $EUID -ne 0 ]]; then
    exec sudo "$0" "$@"
fi
user=${SUDO_USER:-}

stop_timers() {
    local u
    for u in $(systemctl list-units --all --plain --no-legend "$UNIT-*" 2>/dev/null | awk '{print $1}'); do
        systemctl stop "$u" 2>/dev/null || true
    done
}

ends_at() {
    systemctl list-timers --all --plain --no-legend "$UNIT-*" 2>/dev/null | head -1 |
        awk '{print $1, $2, $3, $4}'
}

# Leftover from the first version of this script, which sudo-rs can't read
# once /run/sudoers.d is gone (after a reboot): remove it.
if [[ -e $DIR/00-agent-sudo ]] && grep -q '@includedir /run/sudoers.d' "$DIR/00-agent-sudo"; then
    rm -f "$DIR/00-agent-sudo"
fi

case "$arg" in
    off)
        rm -f "$RULE"
        stop_timers
        echo "agent-sudo: ended; sudo asks for a password again"
        exit 0
        ;;
    status)
        if [[ -e $RULE ]]; then
            who=$(awk '!/^#/ {print $1; exit}' "$RULE")
            echo "agent-sudo: $who has passwordless sudo until $(ends_at) (or the next reboot)"
        else
            echo "agent-sudo: no grant"
        fi
        exit 0
        ;;
esac

# A duration systemd understands: a number and a unit, e.g. 30min, 2h, 1h30min.
[[ $arg =~ ^([0-9]+(s|sec|m|min|h|hr|hour|hours))+$ ]] || die "not a duration: $arg (try 30min, 2h)"
[[ -n $user && $user != root ]] || die "run it as the user who should get the grant, not as root"
id "$user" >/dev/null 2>&1 || die "no such user: $user"
command -v visudo >/dev/null || die "visudo not found"
command -v systemd-run >/dev/null || die "systemd-run not found"
[[ -d $DIR ]] || die "$DIR missing: this sudo doesn't read a drop-in folder"

# Once: delete any grant at boot, so none outlives a restart.
if [[ ! -e $TMPFILES ]]; then
    printf '# Written by kestrel scripts/agent-sudo.sh: remove its grant at every boot\nr %s\n' "$RULE" >"$TMPFILES"
    chmod 644 "$TMPFILES"
fi

# Written under a name sudo skips (it contains a dot), checked, then moved in.
tmp=$(mktemp "$DIR/.agent-sudo.XXXXXX")
printf '# agent-sudo.sh grant for %s, set %s; removed at the end, by "off" or at boot\n%s ALL=(ALL) NOPASSWD: ALL\n' \
    "$user" "$(date '+%F %T')" "$user" >"$tmp"
chmod 440 "$tmp"
visudo -cqf "$tmp" >/dev/null || { rm -f "$tmp"; die "sudo rejected the rule; nothing changed"; }
mv "$tmp" "$RULE"
if ! visudo -cq >/dev/null; then
    rm -f "$RULE"
    die "sudo's configuration didn't check out with the grant; removed it, nothing changed"
fi

# One end time: replace any earlier grant's timer.
stop_timers
systemd-run --quiet --collect --on-active="$arg" --unit="$UNIT-$(date +%s)" \
    --description="End agent-sudo grant for $user" /usr/bin/rm -f "$RULE"

echo "agent-sudo: $user has passwordless sudo until $(ends_at) (or the next reboot)"
echo "agent-sudo: tell the agent to use 'sudo -n', so it stops instead of asking once the grant ends"
