// SPDX-License-Identifier: GPL-3.0-or-later
// The page frame: top bar, signal chain, rail of pages.
import { LoadPill } from "./LoadStrip";
import { useEffect, useState, type ReactNode } from "react";
import { api, post } from "../api";
import { PAGES } from "../pages";
import { useStore } from "../store";
import { errMsg, nits, type Obj } from "../util";

export function useHashPage(): [string, (id: string) => void] {
  const read = () => {
    const h = location.hash.slice(1);
    return PAGES.some((p) => p.id === h) ? h : "tone";
  };
  const [page, setPage] = useState(read);
  useEffect(() => {
    const on = () => setPage(read());
    addEventListener("hashchange", on);
    return () => removeEventListener("hashchange", on);
  }, []);
  return [page, (id) => { location.hash = id; setPage(id); }];
}

function Mark() {
  // A kestrel hovering, wings spread.
  return (
    <svg className="mark" viewBox="0 0 32 32" aria-hidden="true">
      <path d="M16 9.2c-1.1 0-1.9.8-2.2 1.9L2.5 15.6l9.8-.5L16 25.5l3.7-10.4 9.8.5-11.3-4.5c-.3-1.1-1.1-1.9-2.2-1.9z" />
    </svg>
  );
}

export function TopBar({ theme }: { theme: ReactNode }) {
  const { connected, status, settings, setSettings, patch, toast } = useStore();
  const [profiles, setProfiles] = useState<string[]>([]);
  useEffect(() => {
    api<{ profiles: string[] }>("profiles").then((r) => setProfiles(r.profiles)).catch(() => {});
  }, [connected]);
  const unsaved = !!status?.unsaved;
  const inputs = Object.entries((settings.input?.virtual_inputs || {}) as Record<string, { name: string }>);
  const selected: string = settings.input?.selected || "";
  const inputName = selected && settings.input.virtual_inputs[selected]?.name;
  const run = async (path: string, ok: string, body?: Obj) => {
    try {
      const r = await post<Obj>(path, body);
      if (r && "tonemap" in r) setSettings(r);
      toast(ok);
    } catch (e) {
      toast(errMsg(e));
    }
  };
  return (
    <header className="bar">
      <div className="brand">
        <Mark />
        <span>Kestrel</span>
        <span className={"conn" + (connected ? " ok" : "")} role="status" title={connected ? "Engine connected" : "Engine not answering"} />
      </div>
      <div className="actions">
        <LoadPill />
        {theme}
        {inputs.length > 0 && (
          <select aria-label="Input" value={selected} title="The input in use. Picture changes are kept with it"
            onChange={(e) => patch({ input: { selected: e.target.value } }).catch((x) => toast(errMsg(x)))}>
            <option value="">No input (shared settings)</option>
            {inputs.map(([id, v]) => <option key={id} value={id}>{v.name}</option>)}
          </select>
        )}
        <select aria-label="Load a profile" value="" onFocus={() => api<{ profiles: string[] }>("profiles").then((r) => setProfiles(r.profiles)).catch(() => {})}
          onChange={(e) => e.target.value && run(`profiles/${encodeURIComponent(e.target.value)}/load`, "Loaded " + e.target.value)}>
          <option value="">Profiles</option>
          {profiles.map((p) => <option key={p} value={p}>{p}</option>)}
        </select>
        {unsaved && <button type="button" className="btn ghost" title="Undo every change since the last Save" onClick={() => run("revert", "Back to the saved settings")}>Revert</button>}
        {unsaved && inputName && (
          <button type="button" className="btn ghost" title={`Changes made on ${inputName} since the last Save go to every input`}
            onClick={() => run("save", "Saved for all inputs", { scope: "all" })}>Save for all</button>
        )}
        <button type="button" className={"btn" + (unsaved ? " unsaved" : "")}
          title={unsaved ? "Changes not saved yet: Save keeps them after a restart" : "Keep these settings after a restart"}
          onClick={() => run("save", inputName ? `Saved for ${inputName}` : "Settings saved")}>Save</button>
      </div>
    </header>
  );
}

// The signal chain: each stage of the picture's path with its live state.
export function Chain({ page, go }: { page: string; go: (id: string) => void }) {
  const { status: s, settings } = useStore();
  const src = s?.source || {}, out = s?.output || {}, tn = s?.tone || {}, c = s?.counters || {};
  const cap = s?.capture;
  const interp = settings.interp || {}, geo = settings.geometry || {}, asp = settings.aspect || {};
  const ai = s?.ai_upscaling || {};
  const stages: { id: string; name: string; main: string; sub: string }[] = [
    { id: "input", name: "Source", main: src.signal === "none" ? (cap?.problem ? "Not captured" : "No signal") : src.height ? `${src.height}p ${src.hdr ? "HDR" : "SDR"}` : "–",
      sub: src.signal === "none" ? (cap?.problem && cap.height ? `source sends ${cap.height}p${Math.round(cap.fps)}` : src.description || "") :
        src.height ? `${(src.fps || 0).toFixed(3)} fps${cap?.format ? ` · ${cap.format}` : ""}${src.audio ? " · sound" : ""}${src.max_cll ? ` · MaxCLL ${nits(src.max_cll)}` : src.mastering_nits ? ` · mastered ${nits(src.mastering_nits)}` : ""}` : "no source" },
    { id: "tone", name: "Tone mapping", main: tn.target_peak_nits ? `${nits(tn.frame_peak_nits)} → ${nits(tn.target_peak_nits)} nits` : "–",
      sub: tn.target_peak_nits ? `average ${(tn.avg_pq * 100).toFixed(0)}% · ${c.scene_cuts ?? 0} cuts` : "" },
    { id: "shape", name: "Shape", main: s?.aspect?.ratio ? `${s.aspect.ratio.toFixed(2)}:1` : "–",
      sub: `${(asp.mode || "").replace(/_/g, " ")}${s?.aspect?.lock === "ratio" ? " · locked" : s?.aspect?.lock === "widen" ? " · widen only" : ""}${s?.aspect?.subtitles ? " · subtitles in the bar" : ""}` },
    { id: "motion", name: "Motion", main: interp.enabled && !s?.game_mode ? `to ${interp.target_hz} Hz` : s?.game_mode ? "game mode" : "off",
      sub: interp.enabled ? `${c.synthesized ?? 0} made · ${c.flow_late ?? 0} late` : `${c.dropped ?? 0} dropped` },
    { id: "geometry", name: "Geometry", main: geo.enabled ? "on" : "off", sub: geo.pattern && geo.pattern !== "off" ? `${geo.pattern} pattern` : "" },
    { id: "display", name: "Output", main: out.height ? `${out.height}p ${(out.refresh || 0).toFixed(2)} Hz` : "–",
      sub: `${(settings.display?.output || "").replace(/_/g, " ")} · clock ${s?.clock?.mode || "–"}${
        ai.state === "active" ? " · AI upscaling" : ai.state === "failed" || ai.state === "too_slow" ? " · AI upscaling off (" + (ai.state === "failed" ? "failed" : "too slow") + ")" : ""}` },
  ];
  return (
    <nav className="chain" aria-label="Signal chain">
      {stages.map((st, i) => (
        <button key={st.id} type="button" className="stage" aria-current={page === st.id ? "page" : undefined} onClick={() => go(st.id)}>
          <span className="st">{i + 1} · {st.name}</span>
          <b>{st.main}</b>
          <small>{st.sub || " "}</small>
        </button>
      ))}
    </nav>
  );
}

export function Rail({ page, go }: { page: string; go: (id: string) => void }) {
  const sections = [...new Set(PAGES.map((p) => p.section))];
  return (
    <nav className="rail" aria-label="Settings pages">
      {sections.map((sec) => (
        <div className="rail-sec" key={sec}>
          <span className="rail-h">{sec}</span>
          {PAGES.filter((p) => p.section === sec).map((p) => (
            <a key={p.id} href={"#" + p.id} aria-current={page === p.id ? "page" : undefined}
              onClick={(e) => { e.preventDefault(); go(p.id); }}>
              {p.title}
            </a>
          ))}
        </div>
      ))}
    </nav>
  );
}
