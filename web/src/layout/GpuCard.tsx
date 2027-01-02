// SPDX-License-Identifier: GPL-3.0-or-later
// The graphics card's temperature, power, fan and clock. The card itself says
// when it slows down because of heat or power; that colours the lines.
import { Line } from "./CaptureCard";

export interface GpuInfo {
  name?: string; busy?: number; decoder?: number; mem_used_mb?: number; mem_total_mb?: number;
  temp_c?: number; clock_mhz?: number; clock_max_mhz?: number; power_w?: number; fan_percent?: number; slowed?: string[];
}

export function GpuCard({ g }: { g?: GpuInfo }) {
  if (!g) return null;
  const slowed = g.slowed || [];
  return (
    <div className="cap">
      <h4>GPU</h4>
      {g.temp_c !== undefined && <Line name="GPU temperature" lv={slowed.includes("temperature") ? "bad" : "ok"}
        help="Red when the card slows down because of heat" text={`${g.temp_c.toFixed(0)} °C`} />}
      {g.power_w !== undefined && <Line name="GPU power" lv={slowed.some((s) => s.startsWith("power")) ? "bad" : "ok"}
        help="Red when the card slows down at its power limit" text={`${g.power_w.toFixed(0)} W`} />}
      {g.fan_percent !== undefined && <Line name="GPU fan" help="Many cards stop their fans while they are cool"
        text={g.fan_percent > 0 ? `${g.fan_percent.toFixed(0)} %` : "off"} />}
      {g.clock_mhz !== undefined && <Line name="GPU clock" help="Now, and the most the card can do"
        text={`${g.clock_mhz.toFixed(0)}${g.clock_max_mhz ? " of " + g.clock_max_mhz.toFixed(0) : ""} MHz`} />}
      {slowed.length > 0 && <p className="note bad">Slowed down: {slowed.join(", ")}</p>}
      {g.name && <p className="note">{g.name}</p>}
    </div>
  );
}
