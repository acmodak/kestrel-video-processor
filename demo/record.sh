#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Records the demo's material from a local build: the demo film (rendered by
# tools/make_demo_clip.py, needs numpy and ffmpeg with libx265) and the
# built-in test material. Needs a build in ./build (and Pillow for JPEG previews).
set -euo pipefail
cd "$(dirname "$0")/.."
K=build/kestreld
SOCK=$(mktemp -u /tmp/kestrel-demo.XXXX.sock)
COMMON='"display":{"width":1920,"height":1080,"output":"sdr_bt2020","peak_nits":150},"tonemap":{"contrast_recovery":0}'
record() { # INPUT OUT FRAMES EVERY TITLE EXTRA
    "$K" -c /dev/null --socket "$SOCK" -i "$1" -o null-paced -s "{$COMMON$6}" >/dev/null 2>&1 &
    local pid=$!
    for _ in $(seq 50); do [[ -S "$SOCK" ]] && break; sleep 0.1; done
    sleep 1
    python3 tools/record_demo.py --socket "$SOCK" --frames "$3" --every "$4" --title "$5" "$2"
    kill "$pid"; wait "$pid" 2>/dev/null || true
}
FILM=build/demo_film.mkv
[[ -f $FILM ]] || python3 tools/make_demo_clip.py "$FILM"
record "file:$FILM" demo/data/clip.json 60 0.083 "Lake at sunset" ',"input":{"loop":true}'
record testpattern demo/data/testpattern.json 48 0.083 "Built-in test material" ''

# Default settings and the settings schema, as the engine reports them.
"$K" -c /dev/null --socket "$SOCK" -i testpattern -o null-paced >/dev/null 2>&1 &
pid=$!
for _ in $(seq 50); do [[ -S "$SOCK" ]] && break; sleep 0.1; done
python3 - "$SOCK" <<'PY'
import json, sys
sys.path.insert(0, "ui")
from kestrel_ui.engine_client import EngineClient
e = EngineClient(sys.argv[1])
for cmd, key, out in (("schema", "schema", "demo/data/schema.json"), ("get_settings", "settings", "demo/data/settings.json")):
    with open(out, "w") as f:
        json.dump(e.call(cmd)[key], f, indent=1, sort_keys=True)
    print(out)
PY
kill "$pid"; wait "$pid" 2>/dev/null || true
