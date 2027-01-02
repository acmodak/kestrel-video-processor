// SPDX-License-Identifier: GPL-3.0-or-later
// The monitor column: the processed picture, the waveform, and one of the tone
// curve, histogram or peak history.
import { useEffect, useRef, useState, type ReactNode, type RefObject } from "react";
import { drawCurve, drawHist, drawHistory, drawWaveform, type Curve, type HistoryPoint, type Waveform } from "../scopes";
import { usePoll, useStore } from "../store";
import { Seg } from "../ui";
import { Transport } from "./Transport";
import { nits } from "../util";

interface Scopes {
  curve?: Curve;
  waveform?: Waveform;
  preview?: { src: string };
}
type WfOpts = { mode: Waveform["mode"]; scale: Waveform["scale"]; colour: boolean; gain: number };
const WF_KEY = "kestrel.waveform";

function loadWf(): WfOpts {
  const d: WfOpts = { mode: "max", scale: "source", colour: false, gain: 1 };
  try {
    return { ...d, ...JSON.parse(localStorage.getItem(WF_KEY) || "{}") };
  } catch {
    return d;
  }
}

const LEGEND: Record<Waveform["mode"], string> = {
  max: "Brightest of red, green and blue in each pixel: what tone mapping measures and what clips first.",
  luma: "Luminance: the brightness the eye sees. Saturated colours sit lower than in Brightest.",
  rgb: "Red, green and blue over each other; where they meet they add up, so neutral grey is white.",
  parade: "Red, green and blue side by side, each across the whole picture: compare channel levels.",
};

/** Preview width to ask for: what the picture box shows in device pixels,
 * in steps of 128 so resizing doesn't change it all the time. */
function usePreviewWidth(ref: RefObject<HTMLDivElement | null>) {
  const [w, setW] = useState(640);
  useEffect(() => {
    const el = ref.current;
    if (!el) return;
    const measure = () => {
      const px = el.clientWidth * (window.devicePixelRatio || 1);
      setW(Math.min(1280, Math.max(256, Math.ceil(px / 128) * 128)));
    };
    measure();
    const ro = new ResizeObserver(measure);
    ro.observe(el);
    return () => ro.disconnect();
  }, [ref]);
  return w;
}

/** curve: the tone curve, then the waveform. */
export type Graphs = "curve" | "waveform";

export function Monitor({ graphs, first, beside }: { graphs?: Graphs; first?: ReactNode; beside?: ReactNode }) {
  const { status } = useStore();
  const previewRef = useRef<HTMLDivElement>(null);
  const pw = usePreviewWidth(previewRef);
  const [wf, setWf] = useState<WfOpts>(loadWf);
  const [graph, setGraph] = useState<"curve" | "hist" | "history">("curve");
  const [scopes] = usePoll<Scopes>(`scopes?waveform=${wf.mode}&scale=${wf.scale}&colour=${wf.colour ? 1 : 0}&preview=${pw}`, 500);
  const wfRef = useRef<HTMLCanvasElement>(null), curveRef = useRef<HTMLCanvasElement>(null);
  const histRef = useRef<HTMLCanvasElement>(null), histoRef = useRef<HTMLCanvasElement>(null);
  const history = useRef<HistoryPoint[]>([]);

  const set = (p: Partial<WfOpts>) => {
    const n = { ...wf, ...p };
    setWf(n);
    try {
      localStorage.setItem(WF_KEY, JSON.stringify(n));
    } catch {
      /* private mode */
    }
  };

  useEffect(() => {
    if (scopes?.waveform && wfRef.current) drawWaveform(wfRef.current, scopes.waveform, scopes.curve?.target_peak_nits, wf.gain);
    if (scopes?.curve && curveRef.current) drawCurve(curveRef.current, scopes.curve);
  }, [scopes, wf.gain, graph, graphs]);

  useEffect(() => {
    const tn = status?.tone;
    if (!tn) return;
    const h = history.current;
    h.push({ t: performance.now() / 1000, peak: tn.frame_peak_nits, target: tn.target_peak_nits, cut: tn.scene_cut });
    while (h.length && h[h.length - 1].t - h[0].t > 20) h.shift();
    if (graph === "hist" && histRef.current) drawHist(histRef.current, status.histogram, tn.target_peak_nits);
    if (graph === "history" && histoRef.current) drawHistory(histoRef.current, h);
  }, [status, graph, graphs]);

  const c = scopes?.curve;
  const waveform = (
    <section className="pane">
      <div className="pane-head">
        <h2>Waveform</h2>
        <Seg label="Waveform type" value={wf.mode} onChange={(mode) => set({ mode })}
          options={[["max", "Brightest"], ["luma", "Luma"], ["rgb", "RGB"], ["parade", "Parade"]]} />
      </div>
      <div className="pane-opts">
        <select aria-label="Waveform scale" value={wf.scale} onChange={(e) => set({ scale: e.target.value as WfOpts["scale"] })}>
          <option value="source">Source nits</option>
          <option value="display">On the display</option>
        </select>
        <label className="check">
          <input type="checkbox" checked={wf.colour} disabled={wf.mode === "rgb" || wf.mode === "parade"}
            onChange={(e) => set({ colour: e.target.checked })} />
          Picture colours
        </label>
        <label className="gain">
          Trace
          <input type="range" min={0.3} max={3} step={0.05} value={wf.gain} aria-label="Trace brightness"
            onChange={(e) => set({ gain: +e.target.value })} />
        </label>
      </div>
      <canvas ref={wfRef} width={760} height={400} />
      <p className="cap">
        {LEGEND[wf.mode]} Ticks along the top: {wf.scale === "display" ? "clipped on the display" : "at 10,000 nits"}; along the bottom: black.
      </p>
    </section>
  );
  const graph3 = (
    <section className="pane">
      <Seg label="Graph" value={graph} onChange={setGraph} wide
        options={[["curve", "Tone curve"], ["hist", "Histogram"], ["history", "Peak, 20 s"]]} />
      <canvas ref={curveRef} width={760} height={400} hidden={graph !== "curve"} />
      <canvas ref={histRef} width={760} height={300} hidden={graph !== "hist"} />
      <canvas ref={histoRef} width={760} height={300} hidden={graph !== "history"} />
      <p className="cap">
        {graph === "curve" && c && <>Source nits across, display nits up. Fitted to {nits(c.target_peak_nits)} nits (blue) for a {nits(c.display_peak_nits)}-nit display (orange); dashed: as mastered.</>}
        {graph === "hist" && <>How many pixels sit at each source brightness; past the fitted peak in orange.</>}
        {graph === "history" && <>Frame peak (grey) and the fitted peak (orange) over the last 20 seconds; bars are scene cuts.</>}
      </p>
    </section>
  );
  return (
    <aside className="monitor" aria-label="Picture and graphs">
      {first}
      <section className="pane picture">
        <div className="preview" ref={previewRef}>{scopes?.preview && <img src={scopes.preview.src} alt="Live picture" />}</div>
        <p className="cap">Processed picture, before geometry correction</p>
        <Transport />
      </section>
      {beside}
      {graphs === "curve" && graph3}
      {graphs && waveform}
    </aside>
  );
}
