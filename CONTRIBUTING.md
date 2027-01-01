# Contributing

Thank you for helping. Kestrel is a free, community project.

## Licence of contributions

By submitting a contribution you agree that it is licensed under the same
terms as Kestrel: the GNU GPL v3 or later **with the additional permission in
`LICENSE-EXCEPTION.md`** (linking with the DeckLink SDK, CUDA, TensorRT, the
NVIDIA Optical Flow SDK and the NVIDIA driver). No other agreement is needed,
and you keep the copyright to your work.

Please do not copy code from projects whose licence does not allow it. Code
from other GPL projects is welcome only if its authors also grant the linking
permission, or if it runs in a separate process (such as `ui/`). Never copy code,
algorithms, tuned values or UI from closed products.

## Trained models

Model weights shipped with or for Kestrel (for example RIFE fine-tuned on
film) are published openly, with the training data sources and scripts needed
to reproduce them where their licences allow.

## Before sending a change

```sh
ninja -C build && build/kestrel_tests
(cd ui && python3 -m unittest discover tests)
scripts/ci-smoke.sh build      # the engine end to end; works without a GPU (lavapipe)
```

GitHub Actions runs the same on every pull request and on `main`
(`.github/workflows/ci.yml`), plus a
compile check of the DeckLink and TensorRT code against their public headers.
The runners have no GPU, so real-time pacing, NVDEC, TensorRT and capture are
only tested on real hardware: say in the pull request what you ran it on.

If you change the picture on purpose (a new default, a better scaler), the
reference-frame check will fail. Look at the new frames, then rewrite them with
`scripts/ci-smoke.sh build --update-refs` and commit `tests/data/ref_*.png`.

Add a test for every bug fix. Keep each new source file's SPDX header:
`// SPDX-License-Identifier: GPL-3.0-or-later`.
