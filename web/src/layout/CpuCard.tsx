// SPDX-License-Identifier: GPL-3.0-or-later
// The CPU's temperature and power, and the motherboard's fans.
import { fanStopped, Level, Line, worst } from "./CaptureCard";

export interface CpuInfo { name?: string; temp_c?: number; limit_c?: number; power_w?: number }
export interface BoardFan { name: string; rpm: number }

// A CPU slows itself down at its limit; most that do not report one stop at 95 °C.
const limitOf = (c: CpuInfo) => c.limit_c ?? 95;
const tempLevel = (c: CpuInfo): Level =>
  c.temp_c === undefined ? "ok" : c.temp_c >= limitOf(c) - 5 ? "bad" : c.temp_c >= limitOf(c) - 15 ? "warn" : "ok";

/** The worst of it, for the header. */
export const cpuLevel = (c?: CpuInfo, fans?: BoardFan[]): Level =>
  worst(c ? tempLevel(c) : "ok", fans?.some((f) => fanStopped(f.rpm)) ? "warn" : "ok");

export function CpuCard({ c, fans }: { c?: CpuInfo; fans?: BoardFan[] }) {
  const measured = c && (c.temp_c !== undefined || c.power_w !== undefined);
  if (!measured && !fans?.length) return null;
  return (
    <div className="cap">
      <h4>{!fans?.length ? "CPU" : measured ? "CPU and fans" : "Fans"}</h4>
      {c?.temp_c !== undefined && <Line name="CPU temperature" lv={tempLevel(c)} text={`${c.temp_c.toFixed(0)} °C`}
        help={`Amber from ${limitOf(c) - 15} °C, red from ${limitOf(c) - 5} °C`} />}
      {c?.power_w !== undefined && <Line name="CPU power" text={`${c.power_w.toFixed(0)} W`}
        help="The whole CPU, averaged over the last second" />}
      {fans?.map((f, i) => (
        <Line key={i} name={f.name} lv={fanStopped(f.rpm) ? "warn" : "ok"} help="Names are set in /etc/kestrel/fans"
          text={fanStopped(f.rpm) ? `not turning (${f.rpm} rpm)` : `${f.rpm} rpm`} />
      ))}
      {measured && c?.name && <p className="note">{c.name}</p>}
    </div>
  );
}
