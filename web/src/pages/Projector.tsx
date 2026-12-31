// SPDX-License-Identifier: GPL-3.0-or-later
import { useState } from "react";
import { post } from "../api";
import { useStore } from "../store";
import { Controls, Group, Note, Row, TextBox } from "../ui";
import { errMsg } from "../util";

// Picture modes per content type. JVC codes from its external command
// specification (Picture Mode, PM PM); Sony preset numbers depend on the model.
const JVC_MODES: [string, string][] = [["", "Leave as it is"], ["00", "Film"], ["01", "Cinema"], ["03", "Natural"],
  ["04", "HDR10"], ["0B", "Frame Adapt HDR"], ["0C", "User 1"], ["0D", "User 2"], ["0E", "User 3"], ["0F", "User 4"],
  ["10", "User 5"], ["11", "User 6"], ["14", "HLG"]];

interface PjResult { memory: number; picture_mode: string; error: string }

export function Projector() {
  const { settings, status, change, toast } = useStore();
  const pj = settings.projector || {};
  const st = status?.projector || {};
  const known = pj.type === "jvc" || pj.type === "sony";
  const [last, setLast] = useState<string>("");

  const ask = async (body: object, what: string) => {
    try {
      await post("projector", body);
      toast("Sent " + what);
      setTimeout(async () => {
        const r = await post<PjResult>("projector", { memory: 0 });
        setLast(r.error ? "Last attempt: " + r.error : `Done: ${what}`);
      }, 1800);
    } catch (e) {
      toast(errMsg(e));
    }
  };

  const modeRow = (key: "picture_mode_sdr" | "picture_mode_hdr", name: string, help: string) => {
    const v: string = pj[key] || "";
    const opts = JVC_MODES.some(([c]) => c === v) ? JVC_MODES : [...JVC_MODES, [v, "Code " + v] as [string, string]];
    return (
      <Row name={name} help={help}>
        {pj.type === "jvc" ? (
          <select aria-label={name} value={v} onChange={(e) => change("projector." + key, e.target.value)}>
            {opts.map(([c, n]) => (
              <option key={c} value={c}>
                {n}
                {c ? ` (${c})` : ""}
              </option>
            ))}
          </select>
        ) : (
          <TextBox value={v} label={name} inputMode="numeric" placeholder="leave as it is"
            onCommit={(s) => change("projector." + key, s.trim())} />
        )}
        <button type="button" className="btn ghost" disabled={!v} onClick={() => ask({ picture_mode: v }, "picture mode " + v)}>
          Send now
        </button>
      </Row>
    );
  };

  return (
    <>
      <Group title="Connection">
        <Controls paths={["projector.type", ...(known ? ["projector.host", "projector.port", "projector.password"] : [])]} />
        {!known && (
          <Note>
            Choose a JVC or Sony projector and Kestrel can recall its lens memories when the film&rsquo;s shape changes, and
            switch its picture mode between SDR and HDR.
          </Note>
        )}
      </Group>
      {known && <Group title="Lens memories">
        <Controls paths={["projector.memory_narrow", "projector.memory_medium", "projector.memory_wide", "projector.follow", "projector.hold_seconds"]} />
        <Row name="Recall a memory now"
          help={last || (st.error ? "Last attempt: " + st.error : st.memory ? "Last recalled: memory " + st.memory : "Nothing sent yet")}>
          <div className="keys">
            {[1, 2, 3, 4, 5].map((n) => (
              <button key={n} type="button" className="btn ghost" onClick={() => ask({ memory: n }, "memory " + n)}>
                {n}
              </button>
            ))}
          </div>
        </Row>
        <Note>
          JVC: memories 1–10 are the projector's Installation (lens) memories. Sony: 1 = 1.85:1, 2 = 2.35:1, 3 onwards =
          Custom 1, 2, 3. Save each lens setting on the projector first. Kestrel waits for the shape to settle, and in
          Film mode never moves the lens back to a narrower memory until the next film, so IMAX sections and studio
          logos don't swing it around.
        </Note>
      </Group>}
      {known && <Group title="Picture mode">
          <>
            {modeRow("picture_mode_sdr", "For SDR films and sources", "Sent when the content becomes SDR")}
            {modeRow("picture_mode_hdr", "For HDR films and sources",
              "Sent when the content becomes HDR. Kestrel already tone maps HDR, so this is usually a calibrated SDR/BT.2020 mode, not the projector's own HDR mode")}
            <Note>
              {pj.type === "jvc"
                ? "JVC modes from its control specification; not every model has every mode."
                : "Sony Calib. Preset numbers depend on the model: e.g. 0 Cinema Film 1, 1 Cinema Film 2, then the others in menu order. Check your projector's protocol manual."}{" "}
              Sent when the content changes between SDR and HDR, and when you change the choice here.
            </Note>
          </>
      </Group>}
    </>
  );
}
