# SPDX-License-Identifier: GPL-3.0-or-later
"""Rebuild the RIFE TensorRT engine when the card, its driver or TensorRT has
changed (kestrel-rife-engine.service, before kestreld starts).

An engine is made for one card, driver and TensorRT version. NVIDIA warns when
it is loaded under another driver, and another card may not load it at all.

Works on the engine named in the settings (interp.model_path), and only when
the ONNX model it came from lies next to it under the same name:

    rife_960x540.plan        the engine
    rife_960x540.onnx        the model (tools/export_rife_onnx.py)
    rife_960x540.options     optional: more trtexec options, e.g. --fp16
    rife_960x540.built-for   written here: what the engine was built for
    rife_960x540.log         written here: trtexec's output, last build

A failed build keeps the old engine, and never keeps Kestrel from starting: the
result is always success unless asked with --force.
"""
import argparse
import glob
import json
import os
import shlex
import shutil
import subprocess
import sys

BUILD_TIMEOUT = 240  # seconds; the unit's TimeoutStartSec covers build and load
LOAD_TIMEOUT = 60


def say(msg):
    print(msg, flush=True)


def output(*cmd):
    """A command's output, or None when it is missing or fails."""
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.TimeoutExpired):
        return None
    return r.stdout.strip() if r.returncode == 0 else None


def find_trtexec():
    """trtexec on the PATH, in the TensorRT Kestrel was built with, or where
    NVIDIA's packages and archives put it. TRTEXEC= names another."""
    if os.environ.get("TRTEXEC"):
        places = [os.environ["TRTEXEC"]]
    else:
        places = [shutil.which("trtexec")]
        if os.environ.get("KESTREL_TENSORRT_DIR"):
            places.append(os.path.join(os.environ["KESTREL_TENSORRT_DIR"], "bin/trtexec"))
        places += sorted(glob.glob("/usr/src/tensorrt*/bin/trtexec") + glob.glob("/opt/*/bin/trtexec")
                         + glob.glob("/usr/local/*/bin/trtexec"), reverse=True)
    return next((p for p in places if p and os.path.isfile(p) and os.access(p, os.X_OK)), None)


def current_target():
    """Card, driver and TensorRT version, or None when the card does not answer."""
    gpu = output("nvidia-smi", "--query-gpu=name,driver_version", "--format=csv,noheader")
    if not gpu:
        return None
    return f"{gpu}, TensorRT {output('dpkg-query', '-W', '-f=${Version}', 'libnvinfer-bin') or ''}".strip()


def read(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return ""


def build(trtexec, onnx, options, new, log_path):
    """Build `new` from `onnx`, then load and run it once. True when both work."""
    with open(log_path, "w") as log:
        for cmd, limit in (
                ([trtexec, f"--onnx={onnx}", f"--saveEngine={new}", "--skipInference", *options], BUILD_TIMEOUT),
                ([trtexec, f"--loadEngine={new}"], LOAD_TIMEOUT)):
            try:
                ok = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, timeout=limit).returncode == 0
            except (OSError, subprocess.TimeoutExpired) as e:
                print(e, file=log)
                ok = False
            if not ok:
                return False
    return os.path.isfile(new) and os.path.getsize(new) > 0


def run(settings_path, force=False):
    """0 = nothing to do or rebuilt, 1 = could not check or build."""
    try:
        with open(settings_path) as f:
            engine = json.load(f).get("interp", {}).get("model_path") or ""
    except (OSError, ValueError, AttributeError) as e:
        say(f"cannot read the settings: {e}")
        return 1
    if not engine:
        say("no TensorRT engine in the settings, nothing to do")
        return 0
    base = os.path.splitext(engine)[0]
    onnx, stamp, log = base + ".onnx", base + ".built-for", base + ".log"
    if not os.path.isfile(onnx):
        say(f"no {onnx}: put the model there to have the engine rebuilt after a driver change")
        return 1 if force else 0
    target = current_target()
    if target is None:
        say("the NVIDIA card does not answer, engine left as it is")
        return 1
    was = read(stamp)
    if was == target and not force:
        say(f"engine is current: {target}")
        return 0
    trtexec = find_trtexec()
    if trtexec is None:
        say("trtexec not found (package libnvinfer-bin), engine left as it is; TRTEXEC= names it")
        return 1

    say(f"building {engine} for {target} (was: {was or 'not known'})")
    new = base + ".new"
    try:
        ok = build(trtexec, onnx, shlex.split(read(base + ".options")), new, log)
        if ok:
            if os.path.isfile(engine):
                shutil.copy2(engine, engine + ".previous")
            os.replace(new, engine)
            say("new engine installed")
        else:
            say(f"BUILD FAILED, old engine kept: see {log}")
        # Also after a failure, so a build that cannot work does not hold up
        # every start. --force tries again.
        with open(stamp, "w") as f:
            f.write(target + "\n")
    finally:
        if os.path.exists(new):
            os.remove(new)
    return 0 if ok else 1


def main(argv=None):
    ap = argparse.ArgumentParser(prog="kestrel-rife-engine", description=__doc__.split("\n\n")[0])
    ap.add_argument("-c", "--config", default="/etc/kestrel/kestrel.json", help="Kestrel's settings file")
    ap.add_argument("--force", action="store_true", help="rebuild even if nothing changed")
    a = ap.parse_args(argv)
    try:
        status = run(a.config, a.force)
    except (OSError, ValueError) as e:  # a full disk, a folder not ours, a bad .options file
        say(f"engine left as it is: {e}")
        status = 1
    return status if a.force else 0


if __name__ == "__main__":
    sys.exit(main())
