#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Make Kestrel's apt repository (a folder of files for a web server) from .deb files.
#
#   scripts/build-apt-repo.sh DIR_WITH_DEBS OUT_DIR SIGNING_KEY_FINGERPRINT
#
# The secret key must be in gpg's keyring. Suites, one pair per Ubuntu version:
#   noble-stable,  noble-test       Ubuntu 24.04
#   resolute-stable, resolute-test  Ubuntu 26.04
# "test" holds every version; "stable" only releases, i.e. versions without "~".
# The Ubuntu version is the end of the package version ("+ubuntu26.04");
# packages without it (made before there was a repository) are left out.
#
# Everything is rebuilt each time from the files given: prerelease.yml passes
# the packages of all GitHub releases, so nothing else has to be kept anywhere.
# Needs: apt-utils (apt-ftparchive), gpg.
set -euo pipefail
[[ $# -eq 3 ]] || { sed -n '3,20p' "$0" >&2; exit 1; }
DEBS="$(cd "$1" && pwd)"
mkdir -p "$2"; OUT="$(cd "$2" && pwd)"
KEY="$3"
HERE="$(cd "$(dirname "$0")" && pwd)"
[[ -z "$(ls -A "$OUT")" ]] || { echo "$OUT is not empty" >&2; exit 1; }
declare -A UBUNTU=([24.04]=noble [26.04]=resolute)

cd "$OUT"
n=0
shopt -s nullglob
for deb in "$DEBS"/*.deb; do
    # The file's own words, not its name: GitHub changes "~" and "+" in names.
    name=$(dpkg-deb -f "$deb" Package); version=$(dpkg-deb -f "$deb" Version); arch=$(dpkg-deb -f "$deb" Architecture)
    rel="${version##*+ubuntu}"
    code="${UBUNTU[$rel]:-}"
    if [[ "$version" != *+ubuntu* || -z "$code" ]]; then
        echo "left out: $name $version (no Ubuntu version in it that the repository has)"
        continue
    fi
    suites=("$code-test")
    [[ "$version" == *"~"* ]] || suites+=("$code-stable")
    mkdir -p "pool/$code"
    # "~" and "+" can come back altered from a web server; the name is free to choose.
    file="pool/$code/${name}_$(tr '~+' '--' <<<"$version")_$arch.deb"
    cp "$deb" "$file"
    for s in "${suites[@]}"; do echo "$file" >>".list-$s"; done
    n=$((n + 1))
done
[[ $n -gt 0 ]] || { echo "no packages for the repository in $DEBS" >&2; exit 1; }

for code in "${UBUNTU[@]}"; do
    for channel in stable test; do
        suite="$code-$channel"
        dir="dists/$suite/main/binary-amd64"
        mkdir -p "$dir"
        # Scan a folder of links with this suite's files only.
        rm -rf .scan; mkdir -p .scan
        if [[ -f ".list-$suite" ]]; then
            while IFS= read -r f; do mkdir -p ".scan/$(dirname "$f")"; ln "$f" ".scan/$f"; done <".list-$suite"
            (cd .scan && apt-ftparchive packages pool) >"$dir/Packages"
        else
            : >"$dir/Packages"
        fi
        gzip -9nk "$dir/Packages"
        # By-hash: the list a box asks for is the one its Release file means, also
        # while a new version of the repository is replacing the old one.
        mkdir -p "$dir/by-hash/SHA256"
        for f in Packages Packages.gz; do
            cp "$dir/$f" "$dir/by-hash/SHA256/$(sha256sum <"$dir/$f" | cut -d' ' -f1)"
        done
        apt-ftparchive \
            -o APT::FTPArchive::Release::Origin=Kestrel -o APT::FTPArchive::Release::Label=Kestrel \
            -o APT::FTPArchive::Release::Suite="$suite" -o APT::FTPArchive::Release::Codename="$suite" \
            -o APT::FTPArchive::Release::Architectures=amd64 -o APT::FTPArchive::Release::Components=main \
            -o APT::FTPArchive::Release::Acquire-By-Hash=yes \
            -o APT::FTPArchive::Release::Description="Kestrel video processor ($channel)" \
            release "dists/$suite" >.release
        mv .release "dists/$suite/Release"
        gpg --batch --yes --local-user "$KEY" --digest-algo SHA256 --clearsign -o "dists/$suite/InRelease" "dists/$suite/Release"
        gpg --batch --yes --local-user "$KEY" --digest-algo SHA256 --armor --detach-sign -o "dists/$suite/Release.gpg" "dists/$suite/Release"
        echo "$suite: $(grep -c '^Package: kestrel$' "$dir/Packages" || true) version(s) of kestrel"
    done
done
rm -rf .scan .list-*

gpg --batch --export "$KEY" >kestrel-archive-keyring.gpg
cp "$HERE/setup-apt.sh" setup-apt.sh
cat >index.html <<HTML
<!DOCTYPE html>
<meta charset="utf-8"><title>Kestrel packages</title>
<style>body{font:16px/1.5 system-ui,sans-serif;max-width:42rem;margin:3rem auto;padding:0 1rem}pre{background:#eee;color:#111;padding:.8rem;overflow:auto}</style>
<h1>Kestrel packages</h1>
<p>The apt repository of the <a href="https://github.com/acmodak/kestrel-video-processor">Kestrel video processor</a>,
for Ubuntu 24.04 and 26.04 (x86-64). How to use it:
<a href="https://github.com/acmodak/kestrel-video-processor/blob/main/docs/install.md">docs/install.md</a>.</p>
<p>Signing key: <code>$KEY</code></p>
HTML
touch .nojekyll
echo "repository in $OUT: $n packages, $(du -sh . | cut -f1)"
