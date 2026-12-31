// SPDX-License-Identifier: GPL-3.0-or-later
// What one reaches for during a film, on one page.
import { useCallback, useEffect, useState } from "react";
import { api, post } from "../api";
import { useStore } from "../store";
import { Advanced, Controls, Group, labelOf, Note, Picks } from "../ui";
import { errMsg, type Obj } from "../util";
import { useInputs } from "./Inputs";
import { LockCards, LockPicks } from "./Shape";
import { Remote } from "./Generic";
import { Tracks } from "./Subtitles";

function QuickInputs() {
  const { quick } = useInputs();
  return (
    <Group title="Input">
      <div className="quick">
        {quick.map((c) => (
          <button key={c.id} type="button" className="card line" aria-pressed={c.active} onClick={c.use}>
            <b>{c.name}</b>
            <small>{c.active && !c.state ? "In use" : <span className={"sig " + c.signal}>{c.state || c.where}</span>}</small>
          </button>
        ))}
      </div>
    </Group>
  );
}

function ProfilePicks() {
  const { connected, setSettings, toast } = useStore();
  const [profiles, setProfiles] = useState<string[]>([]);
  const load = useCallback(() => api<{ profiles: string[] }>("profiles").then((r) => setProfiles(r.profiles)).catch(() => {}), []);
  useEffect(() => void load(), [connected, load]);
  const use = async (name: string) => {
    try {
      const r = await post<Obj>(`profiles/${encodeURIComponent(name)}/load`);
      if (r && "tonemap" in r) setSettings(r);
      toast("Loaded " + name);
    } catch (e) {
      toast(errMsg(e));
    }
  };
  return (
    <Group title="Profile">
      {profiles.length ? (
        <Picks label="Load a profile" value={null} options={profiles.map((p) => [p, p])} onChange={use} />
      ) : (
        <Note>None yet. Save one under <a href="#profiles">Profiles &amp; backups</a> to switch all picture settings at once.</Note>
      )}
    </Group>
  );
}

export function Watch() {
  const { settings, status, change } = useStore();
  const interp = settings.interp || {}, a = settings.aspect || {};
  return (
    <>
      <QuickInputs />
      <Group title="Shape">
        <LockCards />
        {a.lock === "ratio" && <LockPicks />}
      </Group>
      <Group title="Picture">
        <Controls paths={["tonemap.brightness"]} />
      </Group>
      <Group title={labelOf("interp.enabled")[0]}>
        <Picks label="Smooth motion" value={interp.enabled ? "on" : "off"} options={[["on", "On"], ["off", "Off"]]}
          onChange={(v) => change("interp.enabled", v === "on")} />
        {status?.game_mode && <Note>Game mode is on now, so no frames are made.</Note>}
        <Controls paths={["input.game_mode"]} />
      </Group>
      <Tracks quiet />
      <ProfilePicks />
      <Advanced title="Remote" about="Works the menu on the screen from here">
        <Remote />
      </Advanced>
    </>
  );
}
