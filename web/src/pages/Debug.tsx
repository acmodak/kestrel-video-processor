// SPDX-License-Identifier: GPL-3.0-or-later
import { useState } from "react";
import { post } from "../api";
import { useStore } from "../store";
import { Group, Note, Row, Switch } from "../ui";
import { errMsg } from "../util";
import { LoadStrip } from "../layout/LoadStrip";

const BYPASS: [string, string][] = [["tonemap", "Tone mapping"], ["interp", "Interpolation"], ["warp", "Geometry / NLS"], ["lut", "3D LUT"], ["ai_limit", "AI upscaling time limit"]];

export function Debug() {
  const { status, toast } = useStore();
  const [path, setPath] = useState("/tmp/kestrel-trace.jsonl");
  const dbg = (cmd: string, body: object, ok?: (r: { path?: string }) => string) =>
    post<{ path?: string }>("debug/" + cmd, body).then((r) => ok && toast(ok(r))).catch((e) => toast(errMsg(e)));
  const b = status?.bypass || {};
  // Flat rows: CPU stages, then the GPU's ("gpu render", ...). Only numbers.
  const ms: [string, number][] = [];
  for (const [k, v] of Object.entries((status?.timings_ms || {}) as Record<string, unknown>)) {
    if (typeof v === "number") ms.push([k, v]);
    else if (v && typeof v === "object")
      for (const [k2, v2] of Object.entries(v as Record<string, unknown>)) if (typeof v2 === "number") ms.push([`${k} ${k2}`, v2]);
  }
  return (
    <>
      <Group title="Load">
        <LoadStrip />
      </Group>
      <Group title="Bypass a stage">
        {BYPASS.map(([k, n]) => (
          <Row key={k} name={n}>
            <Switch checked={!!b[k]} label={n} onChange={(c) => dbg("bypass", { [k]: c })} />
          </Row>
        ))}
      </Group>
      <Group title="Freeze and step">
        <Row name="Hold the picture" help={status?.frozen ? "Frozen" : undefined}>
          <button type="button" className="btn ghost" onClick={() => dbg("freeze", { on: !status?.frozen })}>{status?.frozen ? "Unfreeze" : "Freeze"}</button>
          <button type="button" className="btn ghost" onClick={() => dbg("step", { n: 1 })}>Step</button>
        </Row>
      </Group>
      <Group title="Frame trace">
        <Row name="Write every frame's decisions to">
          <input type="text" aria-label="Trace file" value={path} onChange={(e) => setPath(e.target.value)} />
          <button type="button" className="btn ghost" onClick={() => dbg("trace", { path }, () => "Tracing")}>Start</button>
          <button type="button" className="btn ghost" onClick={() => dbg("trace", { path: "" }, () => "Trace stopped")}>Stop</button>
        </Row>
        <Note>About 40 MB an hour; it stops by itself at 256 MB.</Note>
      </Group>
      <Group title="Save a frame (PFM)">
        <Row name="Stage">
          {["working", "flow", "synth", "final"].map((s) => (
            <button key={s} type="button" className="btn ghost" onClick={() => dbg("tap", { stage: s }, (r) => "Saving " + r.path)}>{s}</button>
          ))}
        </Row>
        <Note>Written next to the engine, in /tmp, as /tmp/kestrel-&lt;stage&gt;.pfm.</Note>
      </Group>
      <Group title="Timings (ms per frame)">
        <table className="timings">
          <tbody>
            {ms.map(([k, v]) => (
              <tr key={k}>
                <td>{k}</td>
                <td>{v.toFixed(2)}</td>
              </tr>
            ))}
          </tbody>
        </table>
      </Group>
    </>
  );
}
