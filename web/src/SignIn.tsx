// SPDX-License-Identifier: GPL-3.0-or-later
// Shown when the box has a password and this browser is not signed in.
import { useState } from "react";
import { post } from "./api";
import { errMsg } from "./util";

export function SignIn() {
  const [pw, setPw] = useState("");
  const [err, setErr] = useState("");
  const [busy, setBusy] = useState(false);
  const go = async (e: React.FormEvent) => {
    e.preventDefault();
    setBusy(true);
    setErr("");
    try {
      await post("auth/login", { password: pw });
      location.reload();
    } catch (x) {
      setErr(errMsg(x));
      setBusy(false);
    }
  };
  return (
    <div className="signin">
      <form onSubmit={go}>
        <svg className="mark" viewBox="0 0 32 32" aria-hidden="true">
          <path d="M16 9.2c-1.1 0-1.9.8-2.2 1.9L2.5 15.6l9.8-.5L16 25.5l3.7-10.4 9.8.5-11.3-4.5c-.3-1.1-1.1-1.9-2.2-1.9z" />
        </svg>
        <h1>Kestrel</h1>
        <p>This box has a password.</p>
        <label>
          Password
          <input type="password" autoComplete="current-password" autoFocus value={pw} onChange={(e) => setPw(e.target.value)} />
        </label>
        {err && <p className="err" role="alert">{err}</p>}
        <button type="submit" className="btn" disabled={busy || !pw}>Sign in</button>
        <p className="note">Stays signed in on this browser for 30 days. Forgotten it? On the box: <code>sudo -u kestrel python3 -m kestrel_ui --clear-password</code></p>
      </form>
    </div>
  );
}
