#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# CI: apt-get update + install with retries.
#
# GitHub's runners sometimes stall in the middle of a package download; one
# stall used to sit until the job's time limit and fail the whole run. Here
# each attempt gets a time limit and apt's own network timeouts, and a stalled
# or failed attempt is tried again (3 attempts).
#
# Usage: scripts/ci-apt.sh PACKAGE...
set -uo pipefail

APT_OPTS=(-o Acquire::Retries=3 -o Acquire::http::Timeout=30 -o Acquire::https::Timeout=30)
# In a container the job is already root, and there may be no sudo.
if [[ $EUID -eq 0 ]]; then SUDO=(env); else SUDO=(sudo); fi
ATTEMPT_LIMIT=${CI_APT_ATTEMPT_SECONDS:-480}

for attempt in 1 2 3; do
    if timeout "$ATTEMPT_LIMIT" "${SUDO[@]}" apt-get "${APT_OPTS[@]}" update -qq &&
       timeout "$ATTEMPT_LIMIT" "${SUDO[@]}" DEBIAN_FRONTEND=noninteractive apt-get "${APT_OPTS[@]}" \
           install -y -qq --no-install-recommends "$@"; then
        exit 0
    fi
    echo "::warning::apt attempt $attempt failed or stalled; trying again"
    # A killed apt can leave its lock and half-configured packages behind.
    "${SUDO[@]}" killall -q apt-get dpkg 2>/dev/null || true
    "${SUDO[@]}" dpkg --configure -a || true
    sleep $((attempt * 10))
done
echo "::error::apt failed 3 times"
exit 1
