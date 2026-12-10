#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Update a box built from source: pull, build, test, install, restart.
#
#   scripts/update.sh            # run as yourself (not with sudo); asks for sudo to install
#   scripts/update.sh --light    # options are passed to install.sh
#
# Stops at the first problem (local changes, a failed build or test) and the
# running Kestrel stays as it was.
set -euo pipefail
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
exec sudo "$ROOT/scripts/install.sh" "$@"
