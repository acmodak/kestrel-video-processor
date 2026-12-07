# Web demo

A demo of Kestrel's web UI that runs in any browser, with no box behind it:
the real interface (`ui/kestrel_ui/web`) on a simulated engine (`demo/mock.js`)
that replays frames recorded from Kestrel. Every tab and control works; the
picture, tone curve and live state come from the recordings, and the
waveform (all four views, both scales) is computed in the browser from the
recorded source pictures, the same way the engine does it. Changes stay in
the browser tab. Nothing controls real hardware, and Kestrel's video
processing itself (GPU, display output, capture) cannot run on a web host.

## Hosting on Vercel

The repository is ready for Vercel: `vercel.json` builds the demo with
`node demo/build.mjs` (Node only, no packages) and serves `demo/dist`. No
domain is needed: Vercel gives the project an address like
`kestrel-video-processor.vercel.app`.

1. Sign in at [vercel.com](https://vercel.com) with GitHub.
2. **Add New… → Project**, choose `acmodak/kestrel-video-processor`, **Import**.
3. Leave the settings as Vercel reads them from `vercel.json` (Framework
   Preset: Other) and press **Deploy**.

From then on, every push to `main` updates the demo, and every pull request
gets its own preview address. A custom domain can be added later under
Project → Settings → Domains.

Other static hosts (Netlify, GitHub Pages, Cloudflare Pages) work too: build
with `node demo/build.mjs` and publish `demo/dist`.

## Trying it locally

```sh
node demo/build.mjs
python3 -m http.server -d demo/dist 8000   # then open http://localhost:8000
```

## Recording new material

`demo/record.sh` runs the local build (`build/kestreld`) on the demo film and
on the built-in test material, records frames over the control
socket with `tools/record_demo.py`, and saves the default settings and the
settings schema. Pillow, if installed, keeps the previews small (JPEG). Run
it again after changes to the engine's settings, so the demo's controls match.

The demo film, a lake at sunset, is made by `tools/make_demo_clip.py`: an
original HDR10 scene rendered in code (sun near 4,000 nits, glints on the
water, dark ridges), so it can be shared freely under the project's licence.
It needs numpy and ffmpeg with libx265; `record.sh` renders it into
`build/demo_film.mkv` when it isn't there.

```sh
demo/record.sh
```

Each recording (`demo/data/*.json`) holds, per frame: the live state, the
tone curve, the preview picture (960 pixels wide), and the measured source picture (PQ,
BT.2020, as an 8-bit PNG). The source picture comes from
`GET /api/scopes?analysis=192`, which tools can also use to draw their own
scopes.

`demo/build.mjs` publishes each recording under a name taken from its
contents (`data/clip.<hash>.json`), and `vercel.json` lets browsers keep those
files for good. A new recording gets a new name, so visitors never see an old
copy after a deploy.
