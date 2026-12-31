// SPDX-License-Identifier: GPL-3.0-or-later
// Is all well: load, delay, frames and the capture card.
import { useStore } from "../store";
import { Group } from "../ui";
import { LoadStrip } from "../layout/LoadStrip";

export function Status() {
  return (
    <Group>
      <LoadStrip />
    </Group>
  );
}

/** Beside the Motion page: what became of the frames. */
export function FrameFacts() {
  const { status } = useStore();
  const c = status?.counters || {}, made = c.synthesized ?? 0, late = c.flow_late ?? 0;
  const facts: [string, string | number][] = [
    ["Film", status?.source?.fps ? `${status.source.fps.toFixed(3)} fps` : "–"],
    ["Screen", status?.output?.refresh ? `${status.output.refresh.toFixed(2)} Hz` : "–"],
    ["In-between frames made", made], ["Too late to be used", late], ["Dropped", c.dropped ?? 0],
  ];
  return (
    <section className="pane">
      <h2>Frames so far</h2>
      {facts.map(([k, v]) => <div className="fact" key={k}><span>{k}</span><b>{v}</b></div>)}
    </section>
  );
}
