#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Once per project: make the key that signs Kestrel's apt repository.
# Run it on your own computer, not in CI. It needs gpg, and changes nothing in
# your own gpg keyring.
#
#   scripts/make-apt-key.sh [FILE]     # default: kestrel-apt-signing-key.asc in your home folder
#
# Then store the file's contents on GitHub as the Actions secret APT_SIGNING_KEY
# and keep a copy somewhere safe and offline: boxes trust this key, so with a
# lost key every box has to be set up again (scripts/setup-apt.sh).
set -euo pipefail
OUT="${1:-$HOME/kestrel-apt-signing-key.asc}"
[[ -e "$OUT" ]] && { echo "$OUT exists already; not replacing a key" >&2; exit 1; }
GNUPGHOME="$(mktemp -d)"; export GNUPGHOME
trap 'gpgconf --kill all 2>/dev/null || true; rm -rf "$GNUPGHOME"' EXIT
# No passphrase: GitHub's machine has to sign without anyone there. No end date:
# an expired key would stop updates on every box.
gpg --batch --quiet --passphrase '' --quick-generate-key \
    "Kestrel apt repository <https://github.com/acmodak/kestrel-video-processor>" rsa4096 sign never
umask 077
gpg --batch --armor --export-secret-keys >"$OUT"
cat <<MSG

Key made: $OUT
Fingerprint: $(gpg --batch --with-colons --list-keys | sed -n 's/^fpr:*\([0-9A-F]*\):/\1/p' | head -1)

1. Put it on GitHub, either
     gh secret set APT_SIGNING_KEY --repo acmodak/kestrel-video-processor <"$OUT"
   or in the browser: repository Settings > Secrets and variables > Actions >
   New repository secret, name APT_SIGNING_KEY, value = the whole file.
2. Repository Settings > Pages > Source: GitHub Actions.
3. Move the file somewhere safe and offline. Never commit it.
MSG
