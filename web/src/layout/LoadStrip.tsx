// SPDX-License-Identifier: GPL-3.0-or-later
// How busy the box is, next to Kestrel's own deadlines. These must fit:
// the GPU's work per refresh (one refresh), motion estimation per film frame
// (one film frame, outside the GPU timer: ncnn/TensorRT run their own work),
// and the present thread's render step on the CPU (one refresh).
import { usePoll, useStore } from "../store";
import { CaptureCard, CaptureCardIdle, captureLevel } from "./CaptureCard";
import { BoardFan, CpuCard, CpuInfo, cpuLevel } from "./CpuCard";
import { DelayCard } from "./Delay";

export interface LoadSample {
  cpu?: number;
  cpus?: number;
  memory?: { used_mb: number; total_mb: number };
  engine?: { cpu: number; rss_mb: number; threads?: { name: string; cpu: number }[] };
  gpu?: {
    name?: string; busy?: number; decoder?: number; mem_used_mb?: number; mem_total_mb?: number;
    temp_c?: number; clock_mhz?: number; clock_max_mhz?: number; power_w?: number; fan_percent?: number; slowed?: string[];
  };
  cpu_info?: CpuInfo;
  fans?: BoardFan[];
  capture_fan?: { rpm: number; percent?: number };
}

type Level = "ok" | "warn" | "bad";
export const level = (share: number): Level => (share > 1 ? "bad" : share > 0.8 ? "warn" : "ok");

interface Deadline { name: string; used: number; budget: number; help: string }

/** Kestrel's deadlines from /api/status. */
export function deadlines(status: Record<string, any> | null): Deadline[] {
  const t = status?.timings_ms || {};
  const g = t.gpu || {};
  const hz = status?.output?.refresh || 0;
  const fps = status?.source?.fps || 0;
  const out: Deadline[] = [];
  if (typeof g.per_refresh === "number" && g.budget > 0)
    out.push({ name: "GPU per refresh", used: g.per_refresh, budget: g.budget,
               help: "Kestrel's GPU work for one picture, against one refresh" });
  if (typeof t.flow === "number" && t.flow > 0 && fps > 0 && status?.interp?.enabled !== false)
    out.push({ name: "Motion per film frame", used: t.flow, budget: 1000 / fps,
               help: "Motion estimation (RIFE or the CPU) for one pair of film frames, against one film frame" });
  const ai = status?.ai_upscaling;
  if (ai?.state === "active" && ai.gpu_ms > 0 && ai.limit_ms > 0)
    out.push({ name: "AI upscaling per film frame", used: ai.gpu_ms, budget: ai.limit_ms,
               help: "The AI upscaler's GPU time for one film frame, against the most it may take before it is switched off" });
  if (typeof t.render === "number" && hz > 0)
    out.push({ name: "Render step (CPU)", used: t.render, budget: 1000 / hz,
               help: "The present thread's time to render one picture, against one refresh" });
  return out;
}

function Bar({ name, share, text, help }: { name: string; share: number; text: string; help?: string }) {
  const lv = level(share);
  return (
    <div className="load-row" title={help}>
      <span className="load-name">{name}</span>
      <span className="load-bar" role="meter" aria-label={name} aria-valuemin={0} aria-valuemax={100}
        aria-valuenow={Math.round(Math.min(share, 1.5) * 100)}>
        <span className={"load-fill " + lv} style={{ width: `${Math.min(share, 1) * 100}%` }} />
      </span>
      <span className={"load-val " + lv}>{text}</span>
    </div>
  );
}

export function LoadStrip() {
  const { status } = useStore();
  const [l] = usePoll<LoadSample>("load", 1000);
  const g = l?.gpu;
  const dl = deadlines(status);
  return (
    <div className="load">
      <div className="load-col">
        <h4>Kestrel's deadlines</h4>
        {dl.length ? dl.map((d) => (
          <Bar key={d.name} name={d.name} share={d.used / d.budget} help={d.help}
            text={`${d.used.toFixed(1)} / ${d.budget.toFixed(1)} ms`} />
        )) : <p className="note">Shown while something plays.</p>}
        <DelayCard />
      </div>
      <div className="load-col">
        <h4>The box</h4>
        {l?.cpu !== undefined && <Bar name="CPU (all cores)" share={l.cpu / 100} text={`${l.cpu.toFixed(0)} %`} />}
        {l?.engine && (
          <Bar name="Engine CPU" share={l.engine.cpu / 100 / Math.max(1, l.cpus || 1)}
            help="100 % = one core fully busy"
            text={`${l.engine.cpu.toFixed(0)} % · ${(l.engine.rss_mb / 1024).toFixed(1)} GB`} />
        )}
        {g?.busy !== undefined && <Bar name="GPU" share={g.busy / 100} text={`${g.busy.toFixed(0)} %`}
          help="All GPU work, motion estimation included" />}
        {g?.decoder !== undefined && <Bar name="Video decoder" share={g.decoder / 100} text={`${g.decoder.toFixed(0)} %`} />}
        {g?.mem_used_mb !== undefined && g.mem_total_mb ? (
          <Bar name="GPU memory" share={g.mem_used_mb / g.mem_total_mb}
            text={`${(g.mem_used_mb / 1024).toFixed(1)} / ${(g.mem_total_mb / 1024).toFixed(1)} GB`} />
        ) : null}
        {l?.memory && <Bar name="Memory" share={l.memory.used_mb / l.memory.total_mb}
          text={`${(l.memory.used_mb / 1024).toFixed(1)} / ${(l.memory.total_mb / 1024).toFixed(1)} GB`} />}
        {g && (
          <p className="note">
            {[g.name, g.temp_c !== undefined && `${g.temp_c.toFixed(0)} °C`,
              g.clock_mhz !== undefined && `${g.clock_mhz.toFixed(0)}${g.clock_max_mhz ? " of " + g.clock_max_mhz.toFixed(0) : ""} MHz`,
              g.power_w !== undefined && `${g.power_w.toFixed(0)} W`,
              g.fan_percent !== undefined && `fan ${g.fan_percent.toFixed(0)} %`].filter(Boolean).join(" · ")}
            {g.slowed?.length ? <b className="bad"> · slowed down: {g.slowed.join(", ")}</b> : null}
          </p>
        )}
        {l?.engine?.threads?.length ? (
          <p className="note">Busiest threads: {l.engine.threads.map((t) => `${t.name} ${t.cpu.toFixed(0)} %`).join(", ")}</p>
        ) : null}
        {!l?.cpu && <p className="note">Measuring…</p>}
        <CpuCard c={l?.cpu_info} fans={l?.fans} />
        {status?.capture ? <CaptureCard c={status.capture} fan={l?.capture_fan} />
          : status?.idle_card ? <CaptureCardIdle c={status.idle_card} fan={l?.capture_fan} /> : null}
      </div>
    </div>
  );
}

/** The header's short line: worst of the deadlines and the GPU. */
export function LoadPill() {
  const { status } = useStore();
  const [l] = usePoll<LoadSample>("load", 2000);
  if (!l || l.cpu === undefined) return null;
  const shares = deadlines(status).map((d) => d.used / d.budget);
  if (l.gpu?.busy !== undefined) shares.push(l.gpu.busy / 100);
  if (l.gpu?.slowed?.length) shares.push(1.01);
  for (const part of [captureLevel(status, l.capture_fan), cpuLevel(l.cpu_info, l.fans)])
    if (part !== "ok") shares.push(part === "bad" ? 1.01 : 0.9);
  const lv = level(Math.max(0, ...shares));
  const deg = (t?: number) => (t === undefined ? "" : ` ${t.toFixed(0)} °C`);
  const bits = [`CPU ${l.cpu.toFixed(0)}%${deg(l.cpu_info?.temp_c)}`];
  if (l.gpu?.busy !== undefined) bits.push(`GPU ${l.gpu.busy.toFixed(0)}%${deg(l.gpu.temp_c)}`);
  if (status?.delay?.from === "card") bits.push(`delay ${Math.round(status.delay.total_ms)} ms`);
  return (
    <a className={"load-pill " + lv} href="#status" title="How busy the box is (Status page for details)">
      {bits.join(" · ")}
    </a>
  );
}
