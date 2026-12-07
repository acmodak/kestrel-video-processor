// SPDX-License-Identifier: GPL-3.0-or-later
import { useState } from "react";
import { post } from "../api";
import { usePoll, useStore } from "../store";
import { ConfirmButton, Group, Note, Row } from "../ui";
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
