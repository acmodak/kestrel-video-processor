# SPDX-License-Identifier: GPL-3.0-or-later
"""kestrel-rife-engine with stand-ins for nvidia-smi, dpkg-query and trtexec."""
import contextlib
import io
import json
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from kestrel_ui import rife_engine  # noqa: E402

TRTEXEC = """#!/bin/sh
echo "$*" >>"$CALLS"
[ -z "$BUILD_FAILS" ] || case "$*" in *--onnx=*) exit 1;; esac
[ -z "$LOAD_FAILS" ] || case "$*" in *--loadEngine=*) exit 1;; esac
for a; do case "$a" in --saveEngine=*) echo "engine for $DRIVER" >"${a#*=}";; esac; done
"""


class RifeEngineTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        bin_dir = self.path("bin")
        os.mkdir(bin_dir)
        for name, text in (("nvidia-smi", '#!/bin/sh\n[ -n "$DRIVER" ] || exit 9\necho "RTX 5070 Ti, $DRIVER"\n'),
                           ("dpkg-query", "#!/bin/sh\nprintf 11.5\n"), ("trtexec", TRTEXEC)):
            self.write(f"bin/{name}", text)
            os.chmod(self.path(f"bin/{name}"), 0o755)
        env = mock.patch.dict(os.environ, {"PATH": bin_dir + ":/usr/bin:/bin", "CALLS": self.path("calls"),
                                           "DRIVER": "580.1", "TRTEXEC": "", "KESTREL_TENSORRT_DIR": ""})
        env.start()
        self.addCleanup(env.stop)
        for k in ("BUILD_FAILS", "LOAD_FAILS"):
            os.environ.pop(k, None)
        self.write("rife.plan", "old engine\n")
        self.write("rife.onnx", "model")
        self.write("settings.json", json.dumps({"interp": {"model_path": self.path("rife.plan")}}))

    def path(self, name):
        return os.path.join(self.dir, name)

    def write(self, name, text):
        with open(self.path(name), "w") as f:
            f.write(text)

    def read(self, name):
        with open(self.path(name)) as f:
            return f.read().strip()

    def calls(self):
        return self.read("calls").splitlines() if os.path.exists(self.path("calls")) else []

    def run_it(self, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            status = rife_engine.main(["-c", self.path("settings.json"), *args])
        return status, out.getvalue()

    def test_builds_once_per_driver(self):
        self.assertIn("new engine installed", self.run_it()[1])
        self.assertEqual(self.read("rife.plan"), "engine for 580.1")
        self.assertEqual(self.read("rife.plan.previous"), "old engine")
        self.assertEqual(self.read("rife.built-for"), "RTX 5070 Ti, 580.1, TensorRT 11.5")
        self.assertEqual(len(self.calls()), 2)  # build, load
        self.assertIn("engine is current", self.run_it()[1])
        self.assertEqual(len(self.calls()), 2)
        os.environ["DRIVER"] = "580.2"
        self.run_it()
        self.assertEqual(self.read("rife.plan"), "engine for 580.2")
        self.assertFalse(os.path.exists(self.path("rife.new")))

    def test_failure_keeps_the_old_engine_and_is_not_repeated(self):
        for how in ("BUILD_FAILS", "LOAD_FAILS"):
            with self.subTest(how), mock.patch.dict(os.environ, {how: "1", "DRIVER": how}):
                status, out = self.run_it()
                self.assertEqual(status, 0)  # kestreld starts all the same
                self.assertIn("BUILD FAILED", out)
                self.assertEqual(self.read("rife.plan"), "old engine")
                self.assertFalse(os.path.exists(self.path("rife.new")))
                n = len(self.calls())
                self.run_it()
                self.assertEqual(len(self.calls()), n)
                self.assertEqual(self.run_it("--force")[0], 1)
                self.assertGreater(len(self.calls()), n)

    def test_options_file(self):
        self.write("rife.options", "--fp16 --optShapes='a b'\n")
        self.run_it()
        self.assertIn("--fp16 --optShapes=a b", self.calls()[0])
        self.write("rife.options", "--bad 'quote")
        status, out = self.run_it("--force")
        self.assertEqual(status, 1)
        self.assertIn("left as it is", out)

    def test_leaves_everything_alone(self):
        def check(text):
            status, out = self.run_it()
            self.assertEqual(status, 0)
            self.assertIn(text, out)
            self.assertEqual(self.calls(), [])
            self.assertEqual(self.read("rife.plan"), "old engine")
            self.assertFalse(os.path.exists(self.path("rife.built-for")))

        with mock.patch.dict(os.environ, {"DRIVER": ""}):
            check("does not answer")
        with mock.patch.dict(os.environ, {"TRTEXEC": "/none/trtexec"}):
            check("trtexec not found")
        os.rename(self.path("rife.onnx"), self.path("x.onnx"))
        check("put the model there")
        self.write("settings.json", "{}")
        check("no TensorRT engine")
        self.write("settings.json", "not json")
        check("cannot read the settings")

    def test_trtexec_next_to_the_tensorrt_built_with(self):
        os.makedirs(self.path("trt/bin"))
        os.rename(self.path("bin/trtexec"), self.path("trt/bin/trtexec"))
        with mock.patch.dict(os.environ, {"KESTREL_TENSORRT_DIR": self.path("trt")}), \
                mock.patch("shutil.which", return_value=None):
            self.assertEqual(rife_engine.find_trtexec(), self.path("trt/bin/trtexec"))


if __name__ == "__main__":
    unittest.main()
