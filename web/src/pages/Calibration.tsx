// SPDX-License-Identifier: GPL-3.0-or-later
import { useRef } from "react";
import { api, del } from "../api";
import { usePoll, useStore } from "../store";
import { Advanced, Control, Controls, Group, Note, Row } from "../ui";
import { errMsg } from "../util";

interface Lut { name: string; path: string; points: number; bytes: number }

export function Calibration() {
  const { settings, status, change, toast } = useStore();
  const [luts, reload] = usePoll<{ dir: string; luts: Lut[] }>("luts", 10000);
  const file = useRef<HTMLInputElement>(null);
  const c = settings.calibration || {};
  const list = luts?.luts || [];

  const lutSelect = (key: "lut3d_path" | "lut3d_path_hdr", empty: string, name: string) => {
    const cur: string = c[key] || "";
    return (
      <select aria-label={name} value={cur} onChange={(e) => change("calibration." + key, e.target.value)}>
        <option value="">{empty}</option>
        {list.map((l) => (
          <option key={l.path} value={l.path}>
            {l.name}
            {l.points ? ` (${l.points}³)` : ""}
          </option>
        ))}
        {cur && !list.some((l) => l.path === cur) && <option value={cur}>{cur}</option>}
      </select>
    );
  };

  const upload = async () => {
    const f = file.current?.files?.[0];
    if (!f) return toast("Choose a .cube file first");
    try {
      const j = await api<Lut>("luts/" + encodeURIComponent(f.name), { method: "POST", raw: f });
      toast(`Added ${j.name} (${j.points}³)`);
      reload();
    } catch (e) {
      toast(errMsg(e));
    }
  };

  const g = status?.calibration;
  let genState = "Off";
  if (g && g.generator !== "off") {
    const pt = g.patch
      ? ` · last patch ${g.patch.rgb.join(", ")} (${g.patch.bits}-bit), ${Math.round(g.patch.window[2] * g.patch.window[3] * 100)}% window`
      : "";
    genState = g.connected ? `Connected · ${g.patches} patches${pt}` : g.error || "Connecting…";
  }

  return (
    <>
      <Group title="Use a LUT">
        <Control path="calibration.enabled" />
        <Row name="LUT for SDR" help="Also used for HDR10 when that has none">{lutSelect("lut3d_path", "None", "LUT for SDR")}</Row>
        <Row name="LUT for HDR10" help="Used when Display → Signal sent is hdr10">{lutSelect("lut3d_path_hdr", "Same as SDR", "LUT for HDR10")}</Row>
        <Row name="Add a LUT" help="A 3D .cube from Calman, ColourSpace, DisplayCAL…">
          <input ref={file} type="file" accept=".cube" aria-label="LUT file" />
          <button type="button" className="btn" onClick={upload}>Upload</button>
        </Row>
        <div className="list">
          {list.length ? (
            list.map((l) => (
              <div className="item" key={l.name}>
                <span>
                  {l.name}
                  <small>{(l.points ? l.points + "³ · " : "") + (l.bytes / 1e6).toFixed(1)} MB</small>
                </span>
                <button type="button" className="btn ghost"
                  onClick={() => del("luts/" + encodeURIComponent(l.name)).then(reload).catch((e) => toast(errMsg(e)))}>
                  Delete
                </button>
              </div>
            ))
          ) : (
            <Note>No LUTs on the box yet.</Note>
          )}
        </div>
      </Group>
      <Advanced title="Make a LUT" about="Measure the screen with calibration software" open={c.generator !== "off"}>
        <Controls paths={["calibration.generator", "calibration.generator_host", "calibration.generator_port", "calibration.lut_on_patterns"]} />
        <Row name="Status">
          <span className="note">{genState}</span>
        </Row>
        <Note>
          While the generator is on, the film pauses and the screen shows only the patches the software sends, exactly as
          sent (no tone mapping, scaling, geometry or subtitles). It is never saved as on: after a restart the box plays
          films again. See docs/calibration.md for each program's set-up.
        </Note>
      </Advanced>
    </>
  );
}
