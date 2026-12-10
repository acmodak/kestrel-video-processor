// SPDX-License-Identifier: GPL-3.0-or-later
import { useState } from "react";
import { post } from "../api";
import { usePoll, useStore } from "../store";
import { ConfirmButton, Group, Note, Row, Seg } from "../ui";
import { errMsg } from "../util";

export function Security() {
  const { toast } = useStore();
  const [a, reload] = usePoll<{ required: boolean; signed_in: boolean }>("auth", 10000);
  const [cur, setCur] = useState(""), [nw, setNw] = useState(""), [again, setAgain] = useState("");
  const on = !!a?.required;
  const change = async (newPw: string, ok: string) => {
    if (newPw && newPw !== again) return toast("The two new passwords differ");
    try {
      await post("auth/password", { current: cur, new: newPw });
      toast(ok);
      setCur(""); setNw(""); setAgain("");
      reload();
    } catch (e) {
      toast(errMsg(e));
    }
  };
  return (
    <>
      <Group title="Password">
        <Row name={on ? "A password is set" : "No password"}
          help={on ? "The web UI, the REST API and the automation server ask for it" : "Anyone on your network can use the web UI and the automation server"}>
          {on && (
            <button type="button" className="btn ghost" onClick={() => post("auth/logout").then(() => location.reload())}>Sign out</button>
          )}
        </Row>
        {on && (
          <Row name="Current password">
            <input type="password" aria-label="Current password" autoComplete="current-password" value={cur} onChange={(e) => setCur(e.target.value)} />
          </Row>
        )}
        <Row name={on ? "New password" : "Password"} help="At least 6 characters; a few words are easy to type and hard to guess">
          <input type="password" aria-label="New password" autoComplete="new-password" value={nw} onChange={(e) => setNw(e.target.value)} />
        </Row>
        <Row name="Again">
          <input type="password" aria-label="New password again" autoComplete="new-password" value={again} onChange={(e) => setAgain(e.target.value)} />
        </Row>
        <div className="buttons">
          <button type="button" className="btn" disabled={nw.length < 6 || (on && !cur)}
            onClick={() => change(nw, on ? "Password changed: everyone else is signed out" : "Password set")}>
            {on ? "Change password" : "Set password"}
          </button>
          {on && (
            <ConfirmButton label="Remove the password" confirm="Click again to remove it"
              onConfirm={() => (cur ? change("", "Password removed") : toast("Type the current password first"))} />
          )}
        </div>
      </Group>
      <RemoteDebug />
      <Group title="Using it">
        <Note>
          Browsers stay signed in for 30 days. Changing the password signs out every other browser and connection.
          Scripts and home-automation systems send it with HTTP Basic authentication, any user name:{" "}
          <code>curl -u :PASSWORD http://box:8080/api/status</code>. The automation server wants{" "}
          <code>AUTH PASSWORD</code> once per connection (docs/automation.md). After five wrong passwords in a minute,
          that address has to wait a minute.
        </Note>
        <Note>
          Forgotten it? On the box: <code>sudo -u kestrel python3 -m kestrel_ui --clear-password</code>.
        </Note>
        <Note>
          The box speaks plain HTTP, which is not encrypted: keep it on your home network. To reach it from outside,
          use a VPN (WireGuard, Tailscale) rather than opening a port on your router.
        </Note>
      </Group>
    </>
  );
}

type Level = "off" | "read" | "control";
type Span = "1h" | "4h" | "restart";
interface RemoteDebugInfo {
  access: Level;
  source: "admin" | "web" | "default";
  until: number;
  until_restart: boolean;
  locked: boolean;
  password_set: boolean;
  commands: { time: number; message: string }[];
}

const LEVEL_NAME: Record<Level, string> = { off: "Off", read: "Read-only", control: "Control" };
const hhmm = (t: number) => new Date(t * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
const when = (t: number) => {
  const d = new Date(t * 1000);
  return d.toDateString() === new Date().toDateString() ? hhmm(t) : d.toLocaleString([], { dateStyle: "short", timeStyle: "short" });
};

// What Claude's debugging tools on the box (the kestrel-debug plugin) may do.
function RemoteDebug() {
  const { toast } = useStore();
  const [r, reload] = usePoll<RemoteDebugInfo>("remote-debug", 5000);
  const [span, setSpan] = useState<Span>("1h");
  if (!r) return null;
  const set = async (access: Level, s: Span = span) => {
    try {
      await post("remote-debug", { access, for: s });
      toast(access === "control" ? "Control allowed" : `Remote debugging: ${LEVEL_NAME[access].toLowerCase()}`);
      reload();
    } catch (e) {
      toast(errMsg(e));
    }
  };
  const now = r.access === "control"
    ? `Control ${r.until ? "until " + hhmm(r.until) : r.until_restart ? "until the box restarts" : "(set by the admin)"}`
    : LEVEL_NAME[r.access] + (r.source === "default" ? " (default)" : "");
  return (
    <Group title="Remote debugging">
      <Note>
        Claude's debugging tools on the box (the kestrel-debug plugin, run in Claude Code over SSH) look at the
        engine, its logs and the picture. With Control they can also try things: bypass a stage, freeze, step,
        pause, seek, change settings without saving, revert, press remote keys. They never save settings, stop
        the engine or talk to the projector.
      </Note>
      <Row name="Now" help={r.locked ? "Set by the box's admin in /etc/kestrel/remote-debug.json; change it there" : undefined}>
        <b>{now}</b>
      </Row>
      {!r.locked && (
        <>
          <Row name="Access" help={r.password_set ? "Control ends by itself, then it's back to Read-only" : "Control needs a password (above): anyone on your network could turn it on"}>
            <Seg label="Remote debugging access" value={r.access}
              onChange={(v) => (v === "control" && !r.password_set ? toast("Set a password first") : set(v))}
              options={[["off", "Off"], ["read", "Read-only"], ["control", "Control"]]} />
          </Row>
          <Row name="Control lasts" help="Choosing again starts the time again">
            <Seg label="How long control lasts" value={span}
              onChange={(v) => { setSpan(v); if (r.access === "control") set("control", v); }}
              options={[["1h", "1 hour"], ["4h", "4 hours"], ["restart", "Until restart"]]} />
          </Row>
        </>
      )}
      <h4>Recent control commands</h4>
      {r.commands.length ? (
        <ul className="cmd-log">
          {r.commands.map((c, i) => (
            <li key={i}><time>{when(c.time)}</time> {c.message}</li>
          ))}
        </ul>
      ) : (
        <Note>None in the engine's recent log.</Note>
      )}
    </Group>
  );
}
