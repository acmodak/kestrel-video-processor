// SPDX-License-Identifier: GPL-3.0-or-later
// Everything that can be watched, in one list: named devices (virtual inputs),
// Kodi, and the box's capture inputs, each with its signal and a Use button.
import { useState } from "react";
import { usePoll, useStore } from "../store";
import { Advanced, ConfirmButton, Controls, Group, labelOf, Note, TextBox } from "../ui";
import { errMsg, fmt, get, patchFor, type Obj } from "../util";
import { DelayHint } from "../layout/Delay";
import { Remote } from "./Generic";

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
interface VirtualInput { name: string; port: string; settings: Obj }

const SIGNAL: Record<Port["signal"], string> = { locked: "Signal", none: "No signal", unknown: "Signal not known" };
const show = (v: unknown) => (typeof v === "boolean" ? (v ? "on" : "off") : fmt(v).replace(/_/g, " "));

export interface Choice {
  id: string;
  name: string;
  where: string;
  signal: Port["signal"] | "";
  state: string;
  active: boolean;
  use: () => void;
  port?: Port;
  virtual?: VirtualInput;
}

/** What there is to watch. A port that named devices share is left out of
 * `quick`, since choosing a device there is what one means. */
export function useInputs(): { all: Choice[]; quick: Choice[]; ports: Port[]; kinds: string[]; loaded: boolean; refresh: () => void } {
  const { settings, status, patch, toast } = useStore();
  const [data, refresh] = usePoll<{ kinds: string[]; ports: Port[] }>("inputs", 3000);
  const input = settings.input || {};
  const selected: string = input.selected || "";
  const virtual = (input.virtual_inputs || {}) as Record<string, VirtualInput>;
  const playing = status?.source?.signal;
  const send = (p: Obj) => () => void patch({ input: p }).then(refresh).catch((e) => toast(errMsg(e)));
  const portName = (p: Port) => p.name || p.hw_name || p.id;
  const signalOf = (p: Port): Port["signal"] => (p.active && playing ? (playing === "none" ? "none" : "locked") : p.signal);
  const stateOf = (p: Port) => SIGNAL[signalOf(p)] + (signalOf(p) === "locked" && p.format ? `, ${p.format}` : "");
  const ports = data?.ports || [];
  // Films play through Kodi's input, so either one is "Kodi and films".
  const onKodi = input.source === "kodi" || input.source === "file";

  const named: Choice[] = Object.entries(virtual).map(([id, v]) => {
    const p = ports.find((x) => x.id === v.port);
    return { id, name: v.name, where: v.port === "kodi" ? "Kodi and films" : p ? portName(p) : v.port,
      signal: p ? signalOf(p) : "", state: p ? stateOf(p) : "", active: id === selected, use: send({ selected: id }), virtual: v };
  });
  const kodi: Choice = { id: "kodi", name: "Kodi and films", where: "On this box", signal: "", state: "",
    active: onKodi && !selected, use: send({ source: "kodi" }) };
  const raw: Choice[] = ports.map((p) => ({
    id: p.id, name: portName(p), where: [p.name && p.hw_name, p.kind === "decklink" ? `DeckLink input ${p.device}` : String(p.device)].filter(Boolean).join(", "),
    signal: signalOf(p), state: stateOf(p), active: p.active && !selected, port: p,
    use: send(p.kind === "decklink" ? { source: "decklink", decklink_device: Number(p.device) } : { source: "v4l2", v4l2_device: String(p.device) }),
  }));
  const shared = new Set(Object.values(virtual).map((v) => v.port));
  const all = [...named, kodi, ...raw];
  return { all, quick: all.filter((c) => c.virtual || !shared.has(c.id)), ports, kinds: data?.kinds || [], loaded: !!data, refresh };
}

function InputRow({ c, ports, refresh }: { c: Choice; ports: Port[]; refresh: () => void }) {
  const { schema, status, patch, toast } = useStore();
  const [edit, setEdit] = useState(false);
  const send = (p: Obj) => patch({ input: p }).then(refresh).catch((e) => toast(errMsg(e)));
  const v = c.virtual;
  const own = v ? (schema["input.virtual_inputs"]?.paths || []).filter((p) => get(v.settings, p) !== undefined) : [];
  const change = (x: Obj | null) => send({ virtual_inputs: { [c.id]: x } });
  const rename = (name: string) =>
    v ? name.trim() && change({ name: name.trim() }) : send({ port_names: { [c.id]: name.trim() || null } });
  return (
    <div className={"input-row" + (c.active ? " active" : "")}>
      <div className="item">
        <span>
          <b>{c.name}</b>
          <small>{c.where}{c.state && <> · <span className={"sig " + c.signal}>{c.state}</span></>}</small>
          {c.port && c.port.active && status?.capture?.problem ? <small className="problem">{status.capture.problem}</small> : null}
        </span>
        {(v || c.port) && (
          <button type="button" className="btn ghost" aria-expanded={edit} aria-label={`Edit ${c.name}`} onClick={() => setEdit(!edit)}>
            {edit ? "Done" : v ? "Edit" : "Rename"}
          </button>
        )}
        <button type="button" className={"btn" + (c.active ? "" : " ghost")} disabled={c.active} aria-label={c.active ? `${c.name} is in use` : `Use ${c.name}`}
          onClick={c.use}>{c.active ? "In use" : "Use"}</button>
      </div>
      {edit && (
        <div className="item">
          <TextBox value={v ? v.name : c.port!.name} placeholder="Name, e.g. Apple TV" label={`Name for ${c.name}`} onCommit={rename} />
          {v && (
            <>
              <select aria-label={`Where ${v.name} arrives`} value={v.port} onChange={(e) => change({ port: e.target.value })}>
                {ports.map((p) => <option key={p.id} value={p.id}>{p.name || p.hw_name || p.id}</option>)}
                <option value="kodi">Kodi and films</option>
                {v.port !== "kodi" && !ports.some((p) => p.id === v.port) && <option value={v.port}>{v.port}</option>}
              </select>
              <ConfirmButton label="Delete" onConfirm={() => change(null)} />
            </>
          )}
        </div>
      )}
      {own.length > 0 && (
        <div className="own" aria-label={`Settings kept with ${c.name}`}>
          {own.map((p) => (
            <button type="button" key={p} title="Go back to the shared value" aria-label={`${labelOf(p)[0]}: use the shared value`}
              onClick={() => change({ settings: patchFor(p, null) })}>
              {labelOf(p)[0]}: {show(get(v!.settings, p))} ×
            </button>
          ))}
        </div>
      )}
    </div>
  );
}

function AddDevice({ ports }: { ports: Port[] }) {
  const { settings, patch, toast } = useStore();
  const [open, setOpen] = useState(false);
  const [name, setName] = useState("");
  const [port, setPort] = useState("");
  const taken = settings.input?.virtual_inputs || {};
  const options: [string, string][] = [...ports.map((p) => [p.id, p.name || p.hw_name || p.id] as [string, string]), ["kodi", "Kodi and films"]];
  const full = Object.keys(taken).length >= 16;
  const add = () => {
    let n = 1;
    const id = () => `in${String(n).padStart(2, "0")}`;
    while (id() in taken) n++;
    patch({ input: { virtual_inputs: { [id()]: { name: name.trim(), port: port || options[0][0], settings: {} } } } })
      .then(() => { toast(`Added ${name.trim()}`); setName(""); setOpen(false); }).catch((e) => toast(errMsg(e)));
  };
  if (!open)
    return (
      <div className="buttons">
        <button type="button" className="btn ghost" disabled={full} onClick={() => setOpen(true)}>Add a device behind a receiver</button>
      </div>
    );
  return (
    <div className="editor">
      <Note>
        For devices that arrive on one cable, through a receiver. Each keeps its own tone mapping, look, fit, scaling,
        motion, game mode and signal type; the rest is shared. Switch the receiver to the same device yourself.
      </Note>
      <div className="item">
        <input type="text" aria-label="Name of the new device" placeholder="Name, e.g. Apple TV" maxLength={40} value={name} autoFocus
          onChange={(e) => setName(e.target.value)} onKeyDown={(e) => e.key === "Enter" && name.trim() && add()} />
        <select aria-label="Where it arrives" value={port || options[0][0]} onChange={(e) => setPort(e.target.value)}>
          {options.map(([id, t]) => <option key={id} value={id}>{t}</option>)}
        </select>
        <button type="button" className="btn" disabled={!name.trim()} onClick={add}>Add</button>
        <button type="button" className="btn ghost" onClick={() => setOpen(false)}>Cancel</button>
      </div>
    </div>
  );
}

export function Input() {
  const { settings } = useStore();
  const { all, ports, kinds, loaded, refresh } = useInputs();
  const input = settings.input || {};
  const active = all.find((c) => c.active);
  const fromKodi = active ? active.id === "kodi" || active.virtual?.port === "kodi" : false;
  const other = !active && { testpattern: "a moving test picture", idle: "nothing (black)", patterns: "a set-up pattern" }[input.source as string];
  return (
    <>
      <Group title="Choose an input">
        <div className="list">
          {all.map((c) => <InputRow key={c.id} c={c} ports={ports} refresh={refresh} />)}
        </div>
        {other && <Note>Showing now: {other}.</Note>}
        {loaded && ports.length === 0 && (
          <Note>
            No capture input found.{" "}
            {kinds.includes("decklink") ? "For a DeckLink card, check that Desktop Video is installed (lsmod | grep blackmagic)."
              : "This build has no DeckLink support (V4L2 devices only)."}
          </Note>
        )}
        <AddDevice ports={ports} />
      </Group>
      <Group title={active ? `Settings for ${active.name}` : "Settings"}>
        <Controls paths={[...(fromKodi ? [] : ["input.capture_signal"]), "input.home"]} />
        <DelayHint />
      </Group>
      <Advanced about="Files, Kodi, capture, remote" open={input.source === "file" && !input.path}>
        <Group title="Source">
          <Controls paths={["input.source", "input.path", "input.loop", "input.hwdec"]} />
        </Group>
        <Group title="Kodi">
          <Controls paths={["input.kodi_host", input.kodi_host === "sway" ? "input.kodi_display" : "input.kodi_socket"]} />
        </Group>
        <Group title="Capture">
          <Controls paths={["input.signal_grace_s", "input.decklink_device", "input.v4l2_device"]} />
        </Group>
        <Group title="Remote control">
          <Controls paths={["input.remote"]} />
          <Remote />
        </Group>
      </Advanced>
    </>
  );
}

/** Beside the Input page: what is arriving. */
export function SignalFacts() {
  const { status } = useStore();
  const s = status?.source || {};
  const facts: [string, string][] = [];
  if (s.signal === "none" || !s.height) {
    facts.push(["Signal", s.signal === "none" ? "None" : "Nothing playing"]);
    if (s.signal === "none") facts.push(["Try", "The cable, and that the device is on"]);
  } else {
    facts.push(["Size", `${s.width} × ${s.height}`], ["Frame rate", `${(s.fps || 0).toFixed(3)} fps`], ["Range", s.hdr ? "HDR" : "SDR"]);
    if (s.max_cll) facts.push(["Brightest pixel (MaxCLL)", `${Math.round(s.max_cll)} nits`]);
    if (s.mastering_nits) facts.push(["Mastered on", `${Math.round(s.mastering_nits)} nits`]);
    if (s.audio) facts.push(["Sound", "Played by Kestrel"]);
  }
  return (
    <section className="pane">
      <h2>Arriving now</h2>
      {facts.map(([k, v]) => <div className="fact" key={k}><span>{k}</span><b>{v}</b></div>)}
    </section>
  );
}
