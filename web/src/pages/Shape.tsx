// SPDX-License-Identifier: GPL-3.0-or-later
// The shape of the screen, of the film, and what happens where they differ:
// three questions, and a drawing of the result.
import { useId, useState, type ReactNode } from "react";
import { panelRect, pixelsUsed, placeShape, throughPanel, type Panel, type ShapeResult, type ShapeSettings } from "../placement";
import { usePoll, useStore } from "../store";
import { Advanced, Cards, Controls, Group, Note, NumberBox, Picks, Row } from "../ui";
import { errMsg, type Obj } from "../util";

const SCREENS: [number, string][] = [[16 / 9, "16:9 (1.78)"], [1.85, "1.85"], [2.35, "2.35"], [2.4, "2.40"]];
const near = (a: number, b: number) => Math.abs(a - b) < 0.004;

// ---- the three questions -----------------------------------------------------------

// What is really sent, once the engine says so: a projector may not take the
// size that is asked for, and smaller films can be sent at their own.
function usePanel(): Panel {
  const { settings, status } = useStore();
  const o = status?.output, d = settings.display || {};
  return o?.width > 0 && o?.height > 0 ? { width: o.width, height: o.height }
    : { width: +d.width || 3840, height: +d.height || 2160 };
}

type Way = "still" | "zoom" | "lens";
const WAYS: [Way, string, string][] = [
  ["still", "One fixed picture", "A TV, or a projector whose zoom and lens stay put"],
  ["zoom", "The projector zooms", "Its zoom makes each film fill the screen"],
  ["lens", "An anamorphic lens", "An extra lens makes the picture wider"],
];
const LENSES = [1.25, 1.33, 1.5];

function ScreenPicks() {
  const { settings, change } = useStore();
  const S = +settings.aspect?.screen_aspect || 16 / 9;
  const at = SCREENS.findIndex(([v]) => near(v, S));
  const [own, setOwn] = useState(at < 0);
  const typed = own || at < 0;
  return (
    <>
      <p className="cap">Shape of your screen</p>
      <Picks label="Screen shape" value={typed ? "own" : String(at)}
        options={[...SCREENS.map(([, n], i) => [String(i), n] as [string, ReactNode]), ["own", "Other"]]}
        onChange={(v) => {
          setOwn(v === "own");
          if (v !== "own") change("aspect.screen_aspect", SCREENS[+v][0]);
        }} />
      {typed && (
        <Row name="Width ÷ height" help="Measure the white part of the screen">
          <NumberBox value={S} min={1} max={3} step={0.01} label="Screen shape" onCommit={(v) => change("aspect.screen_aspect", v)} />
        </Row>
      )}
    </>
  );
}

function LensPicks({ factor }: { factor: number }) {
  const { change } = useStore();
  const known = LENSES.find((f) => near(f, factor));
  const [own, setOwn] = useState(false);
  const typed = own || (factor > 1.001 && !known);
  return (
    <>
      <p className="cap">How much wider the lens makes it</p>
      <Picks label="Lens" value={typed ? "own" : known ? String(known) : null}
        options={[...LENSES.map((f) => [String(f), f.toFixed(2)] as [string, ReactNode]), ["own", "Other"]]}
        onChange={(v) => {
          setOwn(v === "own");
          if (v !== "own") change("aspect.anamorphic_factor", +v);
        }} />
      {typed && (
        <Row name="Lens stretch" help="From the lens maker, 1 to 2">
          <NumberBox value={factor} min={1} max={2} step={0.01} label="Lens stretch" onCommit={(v) => change("aspect.anamorphic_factor", v)} />
        </Row>
      )}
      {factor <= 1.001 && !typed && <Note>Pick your lens: nothing changes until you do.</Note>}
      <Note>Turn off the projector&rsquo;s own anamorphic or stretch mode: Kestrel does that part.</Note>
    </>
  );
}

function FillScreen() {
  const { settings, patch, toast } = useStore();
  const a = settings.aspect || {};
  const factor = +a.anamorphic_factor || 1;
  const panel = usePanel();
  const [lens, setLens] = useState(false); // chosen, but not yet which one
  const [last, setLast] = useState(1); // to come back to after trying another way
  const way: Way = a.projector_zoom ? "zoom" : factor > 1.001 || lens ? "lens" : "still";
  const set = (v: Way) => {
    if (v === way) return;
    if (factor > 1.001) setLast(factor);
    setLens(v === "lens");
    patch({ aspect: { projector_zoom: v === "zoom", anamorphic_factor: v === "lens" ? last : 1 } }).catch((e) => toast(errMsg(e)));
  };
  return (
    <Group title="1. How do you fill your screen?">
      <Cards label="How do you fill your screen?" value={way} options={WAYS} onChange={set} />
      {way === "zoom" ? (
        <Note>
          Kestrel uses the whole panel, {(panel.width / panel.height).toFixed(2)} wide, whatever your screen&rsquo;s shape.
          Set up a <a href="#projector">lens memory</a> for each film shape, or zoom by hand. Subtitles and the menu
          stay on the picture, since the black bars can fall off the screen.
        </Note>
      ) : <ScreenPicks />}
      {way === "lens" && <LensPicks factor={factor} />}
      <Note>
        Sent to the display: {panel.width} × {panel.height}.{" "}
        {panel.width * 9 === panel.height * 16 && way !== "still" && "A 17:9 projector has more: 4K DCI (4096 × 2160). "}
        Change it under <a href="#display">Display</a>.
      </Note>
    </Group>
  );
}

const FILL: [string, string, string][] = [
  ["fit", "Show everything", "Black bars where the shapes differ"],
  ["crop_fill", "Fill, cut the edges", "No bars; part of the picture is lost"],
  ["nls", "Fill, stretch the edges", "No bars; the middle looks natural"],
];

function Fill() {
  const { settings, change } = useStore();
  const mode = settings.aspect?.mode;
  if (settings.aspect?.projector_zoom)
    return (
      <Group title="2. If the film is a different shape">
        <Note>Nothing to choose: Kestrel sends the whole film, and the projector&rsquo;s zoom fills the screen.</Note>
      </Group>
    );
  return (
    <Group title="2. If the film is a different shape">
      <Cards label="If the film is a different shape" value={mode} options={FILL} onChange={(m) => change("aspect.mode", m)} />
      {(mode === "fill_height" || mode === "fill_width") && (
        <Note>Now: always fill the screen&rsquo;s {mode === "fill_height" ? "height" : "width"} (Advanced below).</Note>
      )}
      {mode === "nls" && <Controls paths={["aspect.nls_strength", "aspect.nls_center", "aspect.nls_squeeze", "aspect.nls_crop"]} />}
    </Group>
  );
}

const LOCKS = [1.78, 1.85, 2.0, 2.2, 2.35, 2.39, 2.4];

export function LockPicks() {
  const { settings, patch, toast } = useStore();
  const a = settings.aspect || {};
  return (
    <Picks label="Stay at" value={LOCKS.find((r) => near(r, a.lock_ratio)) ?? null} options={LOCKS.map((r) => [r, r.toFixed(2)])}
      onChange={(r) => patch({ aspect: { lock: "ratio", lock_ratio: r } }).catch((e) => toast(errMsg(e)))} />
  );
}

export function LockCards() {
  const { settings, status, patch, toast } = useStore();
  const a = settings.aspect || {};
  const now: number = status?.aspect?.ratio || 0;
  // "hold" keeps the shape on the screen now; with nothing playing, the last one locked.
  const set = (v: string) =>
    patch({ aspect: { lock: v === "ratio" && now > 0 ? "hold" : v } }).catch((e) => toast(errMsg(e)));
  return (
    <Cards label="If the shape changes during a film" value={a.lock === "hold" ? "ratio" : a.lock} onChange={(v) => a.lock !== v && set(v)}
      options={[
        ["auto", "Follow the film", "The picture changes with it"],
        ["widen", "Only get wider", "Never goes back to a taller shape"],
        ["ratio", "Stay at one shape", now > 0 && a.lock !== "ratio" ? `Keeps ${now.toFixed(2)}, the shape on now` : "Nothing moves"],
      ]} />
  );
}

function Changes() {
  const { settings } = useStore();
  const a = settings.aspect || {};
  return (
    <Group title="3. If the shape changes during a film">
      <LockCards />
      {a.lock === "ratio" && (
        <>
          <LockPicks />
          <Controls paths={["aspect.lock_ratio"]} />
        </>
      )}
      {a.lock !== "auto" && <Controls paths={["aspect.lock_keep"]} />}
      {a.lock === "auto" && !a.auto_detect && (
        <Note>Detect black bars is off (Advanced below), so Kestrel uses the whole frame, bars included.</Note>
      )}
    </Group>
  );
}

export function Shape() {
  const { settings, change } = useStore();
  const a = settings.aspect || {};
  const now = [
    a.vertical_anchor !== "center" && `picture at the ${a.vertical_anchor}`,
    !a.auto_detect && "black bars not detected",
    ["top", "bottom", "left", "right"].some((k) => +a["mask_" + k] > 0) && "black masks on",
    !a.projector_zoom && a.mode === "fill_height" && "always fills the height",
    !a.projector_zoom && a.mode === "fill_width" && "always fills the width",
  ].filter(Boolean).join(", ");
  return (
    <>
      <div className="narrow-only"><ShapePreview /></div>
      <FillScreen />
      <Fill />
      <Changes />
      <Advanced about="Position, black bars, masks" now={now && `In use: ${now}`}>
        <Group title="Position">
          <Controls paths={["aspect.vertical_anchor"]} />
          {!a.projector_zoom && (
            <Row name="Always fill one way" help="For a screen with a fixed height or width, whatever the film's shape">
              <select aria-label="Always fill one way" value={a.mode === "fill_height" || a.mode === "fill_width" ? a.mode : ""}
                onChange={(e) => change("aspect.mode", e.target.value || "fit")}>
                <option value="">Off (question 2 decides)</option>
                <option value="fill_height">Fill the height</option>
                <option value="fill_width">Fill the width</option>
              </select>
            </Row>
          )}
        </Group>
        <Group title="Finding black bars">
          <Controls paths={["aspect.auto_detect", "aspect.detect_threshold", "aspect.detect_hold_frames", "aspect.dark_frame_nits", "aspect.keep_subtitles"]} />
        </Group>
        <Group title="Black masks over the edges">
          <Note>Parts of the output kept black, to hide light on the frame. 0.1 is a tenth of the picture.</Note>
          <Controls paths={["aspect.mask_top", "aspect.mask_bottom", "aspect.mask_left", "aspect.mask_right"]} />
        </Group>
      </Advanced>
    </>
  );
}

// ---- the drawing ---------------------------------------------------------------------

type Case = { name: string; film: number; before: number };
const CASES: Record<string, Case> = {
  tv: { name: "TV, 1.78", film: 16 / 9, before: 16 / 9 },
  flat: { name: "Film, 1.85", film: 1.85, before: 1.85 },
  scope: { name: "Film, 2.39", film: 2.39, before: 2.39 },
  imax: { name: "IMAX scene in a 2.39 film", film: 16 / 9, before: 2.39 },
};

/** What the drawing shows, in words. */
export function shapeText(p: ShapeResult, S: number): string {
  const sides = p.dst.x1 - p.dst.x0 < S * 0.97, ends = p.dst.y1 - p.dst.y0 < 0.97;
  const bars = sides && ends ? "Black on all four sides."
    : sides ? "Black bars at the sides." : ends ? "Black bars above and below."
      : p.stretched ? "Fills the screen, stretched towards the edges." : "Fills the screen.";
  return `${bars} ${p.lost > 0.01 ? `About ${Math.round(p.lost * 100)}% of the picture is cut off.` : "Nothing is cut off."}`;
}

export function ShapePreview() {
  const { settings, status } = useStore();
  const size = usePanel();
  const a = throughPanel((settings.aspect || {}) as ShapeSettings & Obj, size);
  const live: number = status?.aspect?.detected || status?.aspect?.ratio || 0;
  const [pick, setPick] = useState("imax");
  const id = useId();
  const nowCase: Case | null = live > 0 ? { name: `On now, ${live.toFixed(2)}`, film: live, before: status?.aspect?.ratio || live } : null;
  const c = pick === "now" ? nowCase || CASES.scope : CASES[pick];
  const locked = a.lock !== "auto";
  const shown = a.lock === "ratio" || a.lock === "hold" ? +a.lock_ratio : a.lock === "widen" ? Math.max(c.film, c.before) : c.film;
  const S = +a.screen_aspect || 16 / 9;
  const p = placeShape(c.film, shown, locked, a);

  const panel = panelRect(a, size), pw = panel.x1 - panel.x0, ph = panel.y1 - panel.y0;
  const used = pixelsUsed(p.dst, panel, size);
  const spare = pw > S * 1.02 || ph > 1.02; // part of the panel misses the screen

  // The drawing: the panel in the middle, the screen on it, and room around
  // them for what is cut off.
  const W = 480, H = 250;
  const k = Math.min((W * 0.86) / pw, (H * 0.74) / ph);
  const X = (x: number) => (W - pw * k) / 2 + (x - panel.x0) * k, Y = (y: number) => (H - ph * k) / 2 + (y - panel.y0) * k;
  const at = (u: number, v: number) => {
    const [x, y] = p.map(u, v);
    return `${X(x).toFixed(1)},${Y(y).toFixed(1)}`;
  };
  // A line through the picture, in small steps so that a stretch bends it.
  const path = (pts: [number, number][], close = false) => {
    const out: string[] = [];
    const n = pts.length;
    for (let i = 0; i < (close ? n : n - 1); i++) {
      const [u0, v0] = pts[i], [u1, v1] = pts[(i + 1) % n];
      const steps = Math.max(1, Math.ceil(Math.max(Math.abs(u1 - u0), Math.abs(v1 - v0)) * 24));
      for (let s = 0; s < steps; s++) out.push(at(u0 + ((u1 - u0) * s) / steps, v0 + ((v1 - v0) * s) / steps));
    }
    if (!close) out.push(at(...pts[n - 1]));
    return "M" + out.join("L") + (close ? "Z" : "");
  };
  // A true circle in the film, `r` of its height.
  const circle = (u: number, v: number, r: number) =>
    path(Array.from({ length: 40 }, (_, i) => {
      const t = (i / 40) * 2 * Math.PI;
      return [u + (Math.cos(t) * r) / c.film, v + Math.sin(t) * r] as [number, number];
    }), true);
  const hills: [number, number][] = [[0, 0.72], [0.12, 0.6], [0.26, 0.7], [0.42, 0.52], [0.6, 0.68], [0.78, 0.56], [1, 0.7], [1, 1], [0, 1]];
  const scene = (
    <>
      <path d={path([[0, 0], [1, 0], [1, 1], [0, 1]], true)} className="sp-sky" />
      <path d={path(hills, true)} className="sp-hills" />
      {[1, 2, 3, 4, 5, 6, 7].map((i) => <path key={"v" + i} d={path([[i / 8, 0], [i / 8, 1]])} className="sp-grid" />)}
      {[1, 2, 3].map((i) => <path key={"h" + i} d={path([[0, i / 4], [1, i / 4]])} className="sp-grid" />)}
      <path d={circle(0.5, 0.32, 0.15)} className="sp-ball" />
      <path d={circle(0.14, 0.5, 0.15)} className="sp-ring" />
      <path d={circle(0.86, 0.5, 0.15)} className="sp-ring" />
    </>
  );
  const text = a.projector_zoom
    ? "The projector's whole panel. Its zoom then makes the picture fill your screen."
    : shapeText(p, S) + (spare ? " The dashed part of the panel is not used." : "");
  const options: [string, ReactNode][] = Object.entries(CASES).map(([key, v]) => [key, v.name]);
  if (nowCase) options.unshift(["now", nowCase.name]);
  return (
    <section className="pane">
      <h2>{a.projector_zoom ? "On the projector’s panel" : "On your screen"}</h2>
      <svg className="shape-preview" viewBox={`0 0 ${W} ${H}`} role="img" aria-label={text}>
        <defs>
          <clipPath id={id}>
            <rect x={X(p.dst.x0)} y={Y(p.dst.y0)} width={(p.dst.x1 - p.dst.x0) * k} height={(p.dst.y1 - p.dst.y0) * k} />
          </clipPath>
        </defs>
        {spare && <rect x={X(panel.x0)} y={Y(panel.y0)} width={pw * k} height={ph * k} className="sp-panel" />}
        {p.lost > 0.01 && !p.stretched && <g className="sp-lost">{scene}</g>}
        <rect x={X(0)} y={Y(0)} width={S * k} height={k} className="sp-black" />
        <g clipPath={`url(#${id})`}>{scene}</g>
        <rect x={X(0)} y={Y(0)} width={S * k} height={k} className="sp-screen" />
      </svg>
      <p className="shape-says">{text}</p>
      <p className="shape-uses">
        Uses {used.width} × {used.height} of {size.width} × {size.height} pixels
        ({Math.round((100 * used.width * used.height) / (size.width * size.height))}%)
      </p>
      <p className="cap">Try it with</p>
      <Picks label="Example picture" value={pick === "now" && !nowCase ? "scope" : pick} options={options} onChange={setPick} />
    </section>
  );
}

/** What else moves when the shape does, and where it is set up. */
export function ShapeFollowers() {
  const { settings } = useStore();
  const pj = settings.projector || {};
  const [room] = usePoll<{ config: { aspect_hold?: number; triggers: { on: string; enabled: boolean }[] } }>("room", 5000);
  const triggers = room?.config.triggers.filter((t) => t.on === "aspect" && t.enabled).length || 0;
  const lens = pj.type && pj.type !== "none" && pj.follow !== "off" && (pj.memory_narrow || pj.memory_medium || pj.memory_wide);
  return (
    <section className="pane">
      <h2>Also moves with the shape</h2>
      <div className="fact">
        <span>Projector lens</span>
        <a href="#projector">{lens ? `On, after ${pj.hold_seconds} s` : "Off"}</a>
      </div>
      <div className="fact">
        <span>Masking and other devices</span>
        <a href="#room">{triggers ? `${triggers} trigger${triggers > 1 ? "s" : ""}, after ${room?.config.aspect_hold ?? 2} s` : "Off"}</a>
      </div>
    </section>
  );
}
