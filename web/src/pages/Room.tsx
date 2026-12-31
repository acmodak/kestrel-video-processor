// SPDX-License-Identifier: GPL-3.0-or-later
import { useState } from "react";
import { post } from "../api";
import { usePoll, useStore } from "../store";
import { Group, Note, NumberBox, Row, Switch } from "../ui";
import { clone, errMsg } from "../util";

type Action = { type: "tcp" | "udp"; host: string; port: number; data: string } | { type: "http"; method: string; url: string; body: string };
interface Trigger { name: string; enabled: boolean; on: string; is: string; delay: number; action: Action }
interface RoomConfig { automation: { enabled: boolean; port: number }; aspect_hold?: number; triggers: Trigger[] }
interface RoomState {
  config: RoomConfig;
  state: Record<string, string>;
  events: Record<string, string[]>;
  results: Record<string, { at: string; error: string }>;
  automation: { running: boolean; port?: number; clients?: number; error?: string };
}

const EVENT_NAMES: Record<string, string> = { hdr: "Content", aspect: "Film shape", playback: "Playback", input: "Input", game: "Game mode" };
const VALUE_NAMES: Record<string, string> = { hdr: "HDR", sdr: "SDR", narrow: "narrow (16:9, 1.85)", medium: "medium (2.00 to 2.20)",
  wide: "scope (2.2 and wider)", playing: "playing", paused: "paused", ended: "ended", idle: "idle", file: "file",
  menu: "Kodi menus", decklink: "capture", v4l2: "capture (V4L2)", kodi: "Kodi", patterns: "patterns", testpattern: "test pattern", on: "on", off: "off" };

export function Room() {
  const { toast } = useStore();
  const [R, reload] = usePoll<RoomState>("room", 1000);
  const [edit, setEdit] = useState<{ i: number; t: Trigger } | null>(null);
  if (!R) return <Note>Loading…</Note>;
  const cfg = R.config, A = R.automation;

  const save = async (next: RoomConfig) => {
    try {
      await post("room", next);
    } catch (e) {
      toast(errMsg(e));
    }
    reload();
  };
  const withCfg = (f: (c: RoomConfig) => void) => {
    const c = clone(cfg);
    f(c);
    save(c);
  };

  return (
    <>
      <Group title="Masking, lights and other devices">
        <Note>
          Send a message to another device when something changes: screen masking, a receiver or processor, lights, a
          control system. Triggers are kept at once (no Save needed) and are part of backups.
        </Note>
        <div className="list">
          {!cfg.triggers.length && <Note>No triggers yet.</Note>}
          {cfg.triggers.map((t, i) => {
            const a = t.action, res = R.results[String(i)];
            const what = a.type === "http" ? `${a.method} ${a.url}` : `${a.type.toUpperCase()} ${a.host}:${a.port} "${a.data}"`;
            return (
              <div className="item" key={i}>
                <Switch checked={t.enabled} label={"Trigger " + (i + 1)} onChange={(c) => withCfg((n) => (n.triggers[i].enabled = c))} />
                <span>
                  <b>{t.name || "Trigger " + (i + 1)}</b>
                  <small>
                    When {EVENT_NAMES[t.on].toLowerCase()} {t.is ? "becomes " + (VALUE_NAMES[t.is] || t.is) : "changes"}
                    {t.delay ? `, after ${t.delay} s` : ""}: {what}
                    {res ? ` · ${res.at} ${res.error ? "failed: " + res.error : "sent"}` : ""}
                  </small>
                </span>
                <button type="button" className="btn ghost"
                  onClick={async () => {
                    const r = await post<{ error: string }>(`room/test/${i}`).catch((e) => ({ error: errMsg(e) }));
                    toast(r.error ? "Failed: " + r.error : "Sent");
                    reload();
                  }}>Test</button>
                <button type="button" className="btn ghost" onClick={() => setEdit({ i, t: clone(t) })}>Edit</button>
                <button type="button" className="btn ghost" onClick={() => withCfg((n) => n.triggers.splice(i, 1))}>Delete</button>
              </div>
            );
          })}
        </div>
        <Row name="Film shape must last" help="Seconds before a new shape (or a lock) moves the masking: 0 to 10">
          <NumberBox value={cfg.aspect_hold ?? 2} min={0} max={10} step={0.5} label="Film shape must last" onCommit={(s) => withCfg((n) => (n.aspect_hold = s))} />
        </Row>
        {!edit && (
          <div className="buttons">
            <button type="button" className="btn"
              onClick={() => setEdit({ i: -1, t: { name: "", enabled: true, on: "aspect", is: "wide", delay: 0, action: { type: "tcp", host: "", port: 23, data: "" } } })}>
              Add a trigger
            </button>
          </div>
        )}
        {edit && (
          <TriggerEditor events={R.events} init={edit.t} isNew={edit.i < 0} onCancel={() => setEdit(null)}
            onSave={(t) => {
              withCfg((n) => (edit.i >= 0 ? (n.triggers[edit.i] = t) : n.triggers.push(t)));
              setEdit(null);
            }} />
        )}
      </Group>

      <Group title="Now">
        <div className="chips">
          {Object.keys(EVENT_NAMES).map((k) => (
            <span className="chip" key={k}>
              <small>{EVENT_NAMES[k]}</small> {R.state[k] ? VALUE_NAMES[R.state[k]] || R.state[k] : "–"}
            </span>
          ))}
        </div>
      </Group>

      <Group title="Automation server">
        <Row name="Accept control connections"
          help="A plain text protocol over TCP for Control4, Crestron, Savant, RTI, Home Assistant and scripts (docs/automation.md)">
          <Switch checked={cfg.automation.enabled} label="Automation server" onChange={(c) => withCfg((n) => (n.automation.enabled = c))} />
        </Row>
        <Row name="Port" help={A.running ? `Listening on port ${A.port} · ${A.clients} connected` : A.error ? "Not running: " + A.error : "Not running"}>
          <NumberBox value={cfg.automation.port} min={1024} max={65535} label="Port" onCommit={(p) => withCfg((n) => (n.automation.port = p))} />
        </Row>
        <Note>Anyone on your network can connect, as with the web UI. Keep the box on a trusted network.</Note>
      </Group>
    </>
  );
}

function TriggerEditor({ events, init, isNew, onSave, onCancel }: {
  events: Record<string, string[]>; init: Trigger; isNew: boolean; onSave: (t: Trigger) => void; onCancel: () => void;
}) {
  const [t, setT] = useState<Trigger>(init);
  const a = t.action;
  const setA = (p: Partial<Action>) => setT({ ...t, action: { ...a, ...p } as Action });
  return (
    <div className="editor">
      <Row name="Name">
        <input type="text" aria-label="Name" value={t.name} placeholder="e.g. Masking to scope" onChange={(e) => setT({ ...t, name: e.target.value })} />
      </Row>
      <Row name="When">
        <select aria-label="Event" value={t.on} onChange={(e) => setT({ ...t, on: e.target.value, is: "" })}>
          {Object.keys(events).map((k) => <option key={k} value={k}>{EVENT_NAMES[k]}</option>)}
        </select>
        <select aria-label="Value" value={t.is} onChange={(e) => setT({ ...t, is: e.target.value })}>
          <option value="">changes (any value)</option>
          {events[t.on].map((v) => <option key={v} value={v}>becomes {VALUE_NAMES[v] || v}</option>)}
        </select>
      </Row>
      <Row name="Wait first" help="Seconds, for devices that need a moment">
        <NumberBox value={t.delay} min={0} max={60} step={0.5} label="Delay" onCommit={(d) => setT({ ...t, delay: d })} />
      </Row>
      <Row name="Send">
        <select aria-label="Action" value={a.type}
          onChange={(e) => {
            const ty = e.target.value as Action["type"];
            setT({ ...t, action: ty === "http" ? { type: "http", method: "GET", url: "", body: "" }
              : { type: ty, host: "host" in a ? a.host : "", port: "port" in a ? a.port : 23, data: "data" in a ? a.data : "" } });
          }}>
          <option value="tcp">TCP message</option>
          <option value="udp">UDP message</option>
          <option value="http">HTTP request</option>
        </select>
      </Row>
      {a.type === "http" ? (
        <>
          <Row name="Request">
            <select aria-label="Method" value={a.method} onChange={(e) => setA({ method: e.target.value })}>
              {["GET", "POST", "PUT"].map((m) => <option key={m}>{m}</option>)}
            </select>
            <input type="text" aria-label="URL" value={a.url} placeholder="http://controller/scene?mode={aspect}" onChange={(e) => setA({ url: e.target.value })} />
          </Row>
          <Row name="Body">
            <input type="text" aria-label="Body" value={a.body} placeholder="(POST / PUT only)" onChange={(e) => setA({ body: e.target.value })} />
          </Row>
        </>
      ) : (
        <>
          <Row name="To">
            <input type="text" aria-label="Host" value={a.host} placeholder="IP address or name" onChange={(e) => setA({ host: e.target.value })} />
            <NumberBox value={a.port} min={1} max={65535} label="Port" width={96} onCommit={(p) => setA({ port: p })} />
          </Row>
          <Row name="Message" help="Escapes: \r \n \t \xHH. Fields: {aspect} {ratio} {hdr} {playback} {input} {game} {width} {height} {fps}">
            <input type="text" aria-label="Message" value={a.data} placeholder="e.g. MASK 2.40\r" onChange={(e) => setA({ data: e.target.value })} />
          </Row>
        </>
      )}
      <div className="buttons">
        <button type="button" className="btn" onClick={() => onSave(t)}>{isNew ? "Add trigger" : "Save trigger"}</button>
        <button type="button" className="btn ghost" onClick={onCancel}>Cancel</button>
      </div>
    </div>
  );
}
