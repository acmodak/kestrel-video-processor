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
# the next reboot (the rule lives in /run, which a reboot empties).
#
# How: /etc/sudoers.d/00-agent-sudo (written once, checked with visudo) makes
# sudo also read /run/sudoers.d; a grant is /run/sudoers.d/agent-sudo, and a
# systemd timer deletes it at the end.
set -euo pipefail

INCLUDE=/etc/sudoers.d/00-agent-sudo
RUNDIR=/run/sudoers.d
RULE=$RUNDIR/agent-sudo
UNIT=agent-sudo-expire

die() { echo "agent-sudo: $*" >&2; exit 1; }

usage() {
    sed -n '3,15p' "$0" | sed 's/^# \{0,1\}//'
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

case "$arg" in
    off)
        rm -f "$RULE"
        stop_timers
        echo "agent-sudo: ended; sudo asks for a password again"
        exit 0
        ;;
    status)
        if [[ -e $RULE ]]; then
            who=$(awk '{print $1; exit}' "$RULE")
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

# Once: let sudo read rules from /run/sudoers.d. Checked before it's put in place.
if [[ ! -e $INCLUDE ]]; then
    tmp=$(mktemp)
    printf '# Written by kestrel scripts/agent-sudo.sh: temporary grants live in %s\n@includedir %s\n' \
        "$RUNDIR" "$RUNDIR" >"$tmp"
    chmod 440 "$tmp"
    visudo -cqf "$tmp" || { rm -f "$tmp"; die "sudo rejected the include line; nothing changed"; }
    chown root:root "$tmp"
    mv "$tmp" "$INCLUDE"
fi

mkdir -p "$RUNDIR"
chmod 750 "$RUNDIR"
tmp=$(mktemp -p "$RUNDIR" .agent-sudo.XXXXXX)
printf '%s ALL=(ALL) NOPASSWD: ALL\n' "$user" >"$tmp"
chmod 440 "$tmp"
visudo -cqf "$tmp" || { rm -f "$tmp"; die "sudo rejected the rule; nothing changed"; }
mv "$tmp" "$RULE"

# One end time: replace any earlier grant's timer.
stop_timers
systemd-run --quiet --collect --on-active="$arg" --unit="$UNIT-$(date +%s)" \
    --description="End agent-sudo grant for $user" /usr/bin/rm -f "$RULE"
visudo -cq || { rm -f "$RULE"; stop_timers; die "sudo's configuration didn't check out; grant removed"; }

echo "agent-sudo: $user has passwordless sudo until $(ends_at) (or the next reboot)"
echo "agent-sudo: tell the agent to use 'sudo -n', so it stops instead of asking once the grant ends"
