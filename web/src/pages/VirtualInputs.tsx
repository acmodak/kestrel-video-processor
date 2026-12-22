// SPDX-License-Identifier: GPL-3.0-or-later
// Virtual inputs: named sources that share a capture port (behind a receiver),
// each with its own picture settings on top of the shared ones.
import { useState } from "react";
import { usePoll, useStore } from "../store";
import { ConfirmButton, Group, labelOf, Note, TextBox } from "../ui";
import { errMsg, fmt, get, patchFor, type Obj } from "../util";

interface VirtualInput { name: string; port: string; settings: Obj }
interface Port { id: string; hw_name: string; name: string }

const show = (v: unknown) => (typeof v === "boolean" ? (v ? "on" : "off") : fmt(v).replace(/_/g, " "));

export function VirtualInputs() {
  const { settings, schema, patch, toast } = useStore();
  const [data] = usePoll<{ ports: Port[] }>("inputs", 3000);
  const [name, setName] = useState("");
  const [port, setPort] = useState("");
  const inputs = (settings.input?.virtual_inputs || {}) as Record<string, VirtualInput>;
  const selected: string = settings.input?.selected || "";
  const paths = schema["input.virtual_inputs"]?.paths || [];

  // Ports to choose from: the box's own, Kodi, and any already used that is not plugged in now.
  const ports: [string, string][] = (data?.ports || []).map((p) => [p.id, p.name || p.hw_name || p.id]);
  ports.push(["kodi", "Kodi and films"]);
  for (const v of Object.values(inputs)) if (!ports.some(([id]) => id === v.port)) ports.push([v.port, v.port]);
  const newPort = port || ports[0][0];

  const send = (p: Obj, ok?: string) =>
    patch({ input: p }).then(() => ok && toast(ok)).catch((e) => toast(errMsg(e)));
  const edit = (id: string, v: Obj | null) => send({ virtual_inputs: { [id]: v } });
  const add = () => {
    let n = 1;
    while (`in${String(n).padStart(2, "0")}` in inputs) n++;
    send({ virtual_inputs: { [`in${String(n).padStart(2, "0")}`]: { name: name.trim(), port: newPort, settings: {} } } }, "Input added");
    setName("");
  };
  const portSelect = (value: string, onChange: (v: string) => void, label: string) => (
    <select aria-label={label} value={value} onChange={(e) => onChange(e.target.value)}>
      {ports.map(([id, t]) => <option key={id} value={id}>{t}</option>)}
    </select>
  );

  return (
    <Group title="Virtual inputs">
      <Note>
        For sources that arrive on one cable, through a receiver. Each keeps its own tone mapping, look, fit, scaling,
        motion, game mode and capture signal; everything else is shared. Choose an input here or at the top, then change
        settings as usual: the change is kept with that input. Switch the receiver to the same source yourself.
      </Note>
      <div className="list">
        {Object.entries(inputs).map(([id, v]) => {
          const own = paths.filter((p) => get(v.settings, p) !== undefined);
          return (
            <div className="vinput" key={id}>
              <div className="item">
                <TextBox value={v.name} label={`Name of ${v.name}`} onCommit={(t) => edit(id, { name: t })} />
                {portSelect(v.port, (p) => edit(id, { port: p }), `Port of ${v.name}`)}
                <button type="button" className={"btn" + (id === selected ? "" : " ghost")} disabled={id === selected}
                  onClick={() => send({ selected: id })}>
                  {id === selected ? "In use" : "Use"}
                </button>
                <ConfirmButton label="Delete" onConfirm={() => edit(id, null)} />
              </div>
              {own.length > 0 && (
                <div className="own">
                  {own.map((p) => (
                    <button type="button" key={p} title="Go back to the shared value"
                      aria-label={`${labelOf(p)[0]}: use the shared value`}
                      onClick={() => edit(id, { settings: patchFor(p, null) })}>
                      {labelOf(p)[0]}: {show(get(v.settings, p))} ×
                    </button>
                  ))}
                </div>
              )}
            </div>
          );
        })}
        <div className="item">
          <input type="text" aria-label="Name of the new input" placeholder="Name, e.g. Apple TV" maxLength={40} value={name}
            onChange={(e) => setName(e.target.value)} onKeyDown={(e) => e.key === "Enter" && name.trim() && add()} />
          {portSelect(newPort, setPort, "Port of the new input")}
          <button type="button" className="btn" disabled={!name.trim() || Object.keys(inputs).length >= 16} onClick={add}>Add</button>
        </div>
      </div>
    </Group>
  );
}
