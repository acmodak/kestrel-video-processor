// SPDX-License-Identifier: GPL-3.0-or-later
import { useState } from "react";
import { api, del, post } from "../api";
import { LABELS } from "../labels";
import { usePoll, useStore } from "../store";
import { ConfirmButton, Group, Note, Row } from "../ui";
import { errMsg, type Obj } from "../util";

interface Layers { unsaved: boolean; base: boolean; base_differs: string[] }
interface Backup { name: string; created: string; size: number }

// Readable names for the base comparison: the control's label, else its section.
const SECTIONS: Record<string, string> = { tonemap: "Tone mapping", aspect: "Picture shape", geometry: "Geometry",
  scaling: "Scaling", interp: "Motion", display: "Display", audio: "Audio", subtitles: "Subtitles",
  calibration: "Calibration", projector: "Projector", output: "Output", server: "Server" };
const EXTRA: Record<string, string> = { "geometry.red_x": "convergence", "geometry.red_y": "convergence",
  "geometry.blue_x": "convergence", "geometry.blue_y": "convergence", "geometry.conv": "convergence zones",
  "geometry.conv_cols": "convergence zones", "geometry.conv_rows": "convergence zones", "geometry.grid": "fine grid",
  "geometry.grid_cols": "fine grid", "geometry.grid_rows": "fine grid" };
const pretty = (p: string) => {
  const sec = SECTIONS[p.split(".")[0]] || p.split(".")[0];
  const n = EXTRA[p] || (LABELS[p]?.[0] || p.split(".").pop()!.replace(/_/g, " ")).toLowerCase();
  return `${sec}: ${n}`;
};

export function Profiles() {
  const { setSettings, toast } = useStore();
  const [layers, reloadLayers] = usePoll<Layers>("layers", 2000);
  const [bk, reloadBk] = usePoll<{ backups: Backup[] }>("backups", 15000);
  const [profiles, reloadProfiles] = usePoll<{ profiles: string[] }>("profiles", 15000);
  const [name, setName] = useState("");
  const run = async (f: () => Promise<unknown>, ok?: string) => {
    try {
      const r = await f();
      if (r && typeof r === "object" && "tonemap" in (r as Obj)) setSettings(r as Obj);
      if (ok) toast(ok);
    } catch (e) {
      toast(errMsg(e));
    }
    reloadLayers();
    reloadBk();
    reloadProfiles();
  };
  const names = [...new Set((layers?.base_differs || []).map(pretty))];
  const diffs = names.slice(0, 10).join(", ") + (names.length > 10 ? ` and ${names.length - 10} more` : "");

  const download = async (b: Backup) => {
    const data = await api("backups/" + encodeURIComponent(b.name));
    const url = URL.createObjectURL(new Blob([JSON.stringify(data, null, 2)], { type: "application/json" }));
    Object.assign(document.createElement("a"), { href: url, download: b.name + ".json" }).click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  };
  const upload = async (f: File | undefined) => {
    if (!f) return;
    run(async () => post("backups/import", JSON.parse(await f.text())), "Backup uploaded");
  };

  return (
    <>
      <Group title="Settings">
        <Row name={layers?.unsaved ? "Changed since the last save" : "Saved"}
          help="Changes apply at once; Save keeps them after a restart, Revert undoes them">
          <button type="button" className="btn ghost" disabled={!layers?.unsaved} onClick={() => run(() => post("revert"), "Back to the saved settings")}>Revert</button>
          <button type="button" className="btn" disabled={!layers?.unsaved} onClick={() => run(() => post("save"), "Settings saved")}>Save</button>
        </Row>
        <Row name="Base settings"
          help={layers?.base ? (names.length ? `Now different in: ${diffs}` : "The current settings match the base")
            : "A reference to come back to, e.g. right after setting up and calibrating"}>
          {layers?.base && (
            <button type="button" className="btn" disabled={!names.length}
              onClick={() => run(() => post("base/restore"), "Base settings active (Save to keep them)")}>
              Restore base
            </button>
          )}
          <ConfirmButton label={layers?.base ? "Replace base with current" : "Keep current as base"}
            onConfirm={() => run(() => post("base"), "Base settings kept")} />
        </Row>
      </Group>

      <Group title="Backups">
        <Note>
          Saved settings, base settings, profiles and the room set-up. One is made each day when something changed; the
          newest 30 are kept. Calibration LUT files are not included.
        </Note>
        <div className="buttons">
          <button type="button" className="btn" onClick={() => run(() => post("backups"), "Backed up")}>Back up now</button>
          <label className="btn ghost">
            Upload a backup…
            <input type="file" accept=".json,application/json" hidden onChange={(e) => upload(e.target.files?.[0])} />
          </label>
        </div>
        <div className="list">
          {!bk?.backups.length && <Note>No backups yet.</Note>}
          {bk?.backups.map((b) => (
            <div className="item" key={b.name}>
              <span>
                {b.created.replace("T", " ")}
                <small>{(b.size / 1024).toFixed(0)} KB</small>
              </span>
              <button type="button" className="btn ghost" onClick={() => download(b).catch((e) => toast(errMsg(e)))}>Download</button>
              <ConfirmButton label="Restore" confirm="Click again to restore"
                onConfirm={() => run(() => post(`backups/${encodeURIComponent(b.name)}/restore`), "Restored (Save to keep the settings)")} />
              <button type="button" className="btn ghost" onClick={() => run(() => del("backups/" + encodeURIComponent(b.name)))}>Delete</button>
            </div>
          ))}
        </div>
      </Group>

      <Group title="Profiles">
        <Row name="Save the current settings as" help="Profiles hold picture settings only; input and output choices stay as they are">
          <input type="text" aria-label="Profile name" value={name} placeholder="e.g. Film, Game, Daytime TV" onChange={(e) => setName(e.target.value)} />
          <button type="button" className="btn" disabled={!name.trim()}
            onClick={() => run(() => post("profiles/" + encodeURIComponent(name.trim())), "Saved " + name.trim()).then(() => setName(""))}>
            Save profile
          </button>
        </Row>
        <div className="list">
          {!profiles?.profiles.length && <Note>No profiles yet.</Note>}
          {profiles?.profiles.map((n) => (
            <div className="item" key={n}>
              <span>{n}</span>
              <button type="button" className="btn" onClick={() => run(() => post(`profiles/${encodeURIComponent(n)}/load`), "Loaded " + n)}>Load</button>
              <button type="button" className="btn ghost" onClick={() => run(() => del("profiles/" + encodeURIComponent(n)))}>Delete</button>
            </div>
          ))}
        </div>
      </Group>
    </>
  );
}
