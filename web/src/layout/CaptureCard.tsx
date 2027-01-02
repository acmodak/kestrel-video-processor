// SPDX-License-Identifier: GPL-3.0-or-later
// The capture card, next to the CPU and GPU: is it cool, does every frame
// arrive, and does the source's signal stay. Not the input: only how the card
// itself is, since it gets hot either way.
export interface IdleCard { card: string; temp_c: number | null; pcie_gen: number; pcie_lanes: number }
export interface Capture extends IdleCard {
  format: string; width: number; height: number;
  fps: number; fps_in: number | null; frames: number; missed: number; skipped: number; missed_lately: boolean;
  losses: number; lost: boolean; last_loss?: { ago_s: number; length_s: number };
  problem: string;
}
interface Fan { rpm: number; percent?: number }

export type Level = "ok" | "warn" | "bad";
export const worst = (...l: Level[]): Level => (l.includes("bad") ? "bad" : l.includes("warn") ? "warn" : "ok");

const HOT = 75, TOO_HOT = 80; // °C
const tempLevel = (t: number | null): Level => (t === null ? "ok" : t >= TOO_HOT ? "bad" : t >= HOT ? "warn" : "ok");
const rateLevel = (c: Capture): Level =>
  c.lost || c.problem || (c.fps_in !== null && c.fps_in < c.fps * 0.8) ? "bad"
    : c.fps_in !== null && c.fps_in < c.fps * 0.97 ? "warn" : "ok";
// Away, and counted as a loss (not a source changing its own mode): the loss is still growing.
const isAway = (c: Capture) => c.lost && !!c.last_loss && c.last_loss.ago_s === c.last_loss.length_s;
const lossLevel = (c: Capture): Level => (isAway(c) ? "bad" : c.last_loss && c.last_loss.ago_s < 60 ? "warn" : "ok");

/** Slower than any fan runs on purpose: stopped, or its plug is off. */
export const fanStopped = (rpm: number) => rpm < 300;

/** The worst of it, for the header. */
export function captureLevel(status: Record<string, any> | null, fan?: Fan): Level {
  const c: Capture | null = status?.capture, card: IdleCard | null = c || status?.idle_card;
  if (!card) return "ok";
  return worst(tempLevel(card.temp_c), fan && fanStopped(fan.rpm) ? "bad" : "ok",
    c ? worst(rateLevel(c), lossLevel(c), c.missed_lately ? "warn" : "ok") : "ok");
}

const seconds = (s: number) => (s < 10 ? s.toFixed(1) : s.toFixed(0)) + " s";

export function Line({ name, text, lv, help }: { name: string; text: string; lv?: Level; help?: string }) {
  return (
    <div className="cap-row" title={help}>
      <span className="load-name">{name}</span>
      <span className={"load-val " + (lv || "ok")}>{text}</span>
    </div>
  );
}

/** Temperature and fan: the same whether the card is in use or not. */
function Health({ c, fan }: { c: IdleCard; fan?: Fan }) {
  return (
    <>
      {c.temp_c !== null && <Line name="Card temperature" lv={tempLevel(c.temp_c)} help={`Amber from ${HOT} °C, red from ${TOO_HOT} °C`} text={`${c.temp_c} °C`} />}
      {fan && <Line name="Card fan" lv={fanStopped(fan.rpm) ? "bad" : "ok"} help="Set up in /etc/kestrel/capture-fan"
        text={fanStopped(fan.rpm) ? `not turning (${fan.rpm} rpm)` : `${fan.rpm} rpm${fan.percent !== undefined ? ` · ${fan.percent} %` : ""}`} />}
    </>
  );
}
const slot = (c: IdleCard) => c.pcie_gen > 0 && c.pcie_lanes > 0 && `PCIe ${c.pcie_gen}.0 x${c.pcie_lanes}`;

export function CaptureCardIdle({ c, fan }: { c: IdleCard; fan?: Fan }) {
  return (
    <div className="cap">
      <h4>Capture card</h4>
      <Health c={c} fan={fan} />
      <p className="note">{[c.card, slot(c), "not in use"].filter(Boolean).join(" · ")}</p>
    </div>
  );
}

export function CaptureCard({ c, fan }: { c: Capture; fan?: Fan }) {
  const loss = c.last_loss;
  // The engine gives "seconds ago": the box's clock and this device's may differ.
  const at = loss && new Date(Date.now() - loss.ago_s * 1000).toLocaleTimeString([], { hour: "numeric", minute: "2-digit", second: "2-digit" });
  return (
    <div className="cap">
      <h4>Capture card</h4>
      <Line name="Frames arriving" lv={rateLevel(c)} help="Frames received a second, against the source's own rate"
        text={c.lost ? "none" : c.fps_in !== null ? `${c.fps_in.toFixed(1)} of ${c.fps.toFixed(c.fps % 1 ? 3 : 0)} a second`
          : c.frames ? "measuring…" : "none yet"} />
      <Line name="Missed frames" lv={c.missed_lately ? "warn" : "ok"}
        help="Lost before Kestrel got them (the signal, the card or a busy box); skipped: thrown away because Kestrel fell behind"
        text={c.missed || c.skipped ? `${c.missed} lost, ${c.skipped} skipped` : "none"} />
      <Line name="Signal losses" lv={lossLevel(c)}
        help="Times no picture came for over half a second, since this input was chosen. A source changing its own resolution or rate is not counted."
        text={!loss ? "none" : isAway(c) ? `${c.losses}, away for ${seconds(loss.length_s)}` : `${c.losses}, last ${at} for ${seconds(loss.length_s)}`} />
      <Health c={c} fan={fan} />
      {c.problem && <p className="note bad">{c.problem}</p>}
      <p className="note">
        {[c.card, slot(c),
          c.height > 0 && `${c.width}x${c.height}`, c.format].filter(Boolean).join(" · ")}
      </p>
    </div>
  );
}
