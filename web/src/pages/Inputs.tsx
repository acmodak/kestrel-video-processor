// SPDX-License-Identifier: GPL-3.0-or-later
// Capture inputs on the box: each with its signal, a name of the user's
// choosing and a button to switch to it.
import { usePoll, useStore } from "../store";
import { Group, Note, TextBox } from "../ui";
import { errMsg } from "../util";
import { DelayHint } from "../layout/Delay";

interface Port {
  id: string;
  kind: "decklink" | "v4l2";
  device: number | string;
  hw_name: string;
  name: string;
  signal: "locked" | "none" | "unknown";
  format: string;
  active: boolean;
}

const SIGNAL: Record<Port["signal"], string> = { locked: "signal", none: "no signal", unknown: "signal not known" };

export function CaptureInputs() {
  const { patch, toast, status } = useStore();
  const [data, refresh] = usePoll<{ kinds: string[]; ports: Port[] }>("inputs", 3000);
  const playing = status?.source?.signal;
  if (!data) return null;
  const use = (p: Port) =>
    patch({ input: p.kind === "decklink" ? { source: "decklink", decklink_device: Number(p.device) }
                                         : { source: "v4l2", v4l2_device: String(p.device) } })
      .then(refresh).catch((e) => toast(errMsg(e)));
  const rename = (p: Port, name: string) =>
    patch({ input: { port_names: { [p.id]: name.trim() ? name.trim() : null } } })
      .then(refresh).catch((e) => toast(errMsg(e)));
  return (
    <Group title="Capture inputs">
      {data.ports.length === 0 ? (
        <Note>
          No capture input found.{" "}
          {data.kinds.includes("decklink")
            ? "For a DeckLink card, check that Desktop Video is installed (lsmod | grep blackmagic)."
            : "This build has no DeckLink support (V4L2 devices only)."}
        </Note>
      ) : (
        <div className="list">
          {data.ports.map((p) => {
            const signal = p.active && playing ? (playing === "none" ? "none" : "locked") : p.signal;
            return (
              <div className="item" key={p.id}>
                <span>
                  <b>{p.name || p.hw_name || p.id}</b>
                  <small>
                    {p.name ? `${p.hw_name} · ` : ""}
                    {p.kind === "decklink" ? `DeckLink input ${p.device}` : p.device}
                    {" · "}
                    <span className={"sig " + signal}>{SIGNAL[signal]}</span>
                    {signal === "locked" && p.format ? ` · ${p.format}` : ""}
                  </small>
                  {p.active && status?.capture?.problem ? <small className="problem">{status.capture.problem}</small> : null}
                </span>
                <TextBox value={p.name} placeholder="Name, e.g. Apple TV" label={`Name for ${p.hw_name || p.id}`}
                  onCommit={(v) => rename(p, v)} />
                <button type="button" className={"btn" + (p.active ? "" : " ghost")} disabled={p.active}
                  onClick={() => use(p)}>
                  {p.active ? "In use" : "Use"}
                </button>
              </div>
            );
          })}
        </div>
      )}
      <DelayHint />
    </Group>
  );
}
