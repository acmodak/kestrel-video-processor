#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Update a box built from source: pull, build, test, install, restart.
#
#   scripts/update.sh            # run as yourself (not with sudo); asks for sudo to install
#   scripts/update.sh --light    # options are passed to install.sh
#   scripts/update.sh --fresh    # start fresh, settings kept: clean build and tests,
#                                # then uninstall.sh and install.sh (uninstall.sh --reinstall)
#
# Stops at the first problem (local changes, a failed build or test) and the
# running Kestrel stays as it was.
set -euo pipefail
FRESH=0
if [[ "${1:-}" == --fresh ]]; then FRESH=1; shift; fi
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
if [[ $EUID -eq 0 ]]; then
    echo "run as yourself, not with sudo (git and the build stay yours; it asks for sudo to install)" >&2
    exit 1
fi
cd "$ROOT"
branch=$(git rev-parse --abbrev-ref HEAD)
if [[ "$branch" != main ]]; then
    echo "on branch $branch: switching to main"
    git checkout main
fi
before=$(git rev-parse --short HEAD)
git pull --ff-only
after=$(git rev-parse --short HEAD)
if [[ "$before" == "$after" ]]; then
    echo "already up to date ($after); reinstalling anyway"
else
    git log --oneline "$before..$after"
fi
if [[ $FRESH -eq 1 ]]; then
    exec sudo "$ROOT/scripts/uninstall.sh" --reinstall -- "$@"
fi
exec sudo "$ROOT/scripts/install.sh" "$@"
