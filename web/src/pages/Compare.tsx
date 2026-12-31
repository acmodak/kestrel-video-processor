// SPDX-License-Identifier: GPL-3.0-or-later
// Side-by-side comparison on the projector: on the left the settings as they
// are now, on the right what to compare with. Live only, never saved.
import { useState } from "react";
import { post, postDownload } from "../api";
import { useStore } from "../store";
import { Advanced, Controls, Group, Note, Picks } from "../ui";
import { errMsg } from "../util";

type Mode = "off" | "original" | "held" | "motion" | "upscaler";
const NAMES: Record<Mode, [string, string]> = {
  off: ["Off", "Shows the film twice on the screen, side by side, to judge a change."],
  original: ["Original", "Right half: the film with tone mapping, look, debanding, 3D LUT and motion all off. In SDR, highlights above the display's peak then clip to white."],
  held: ["Before", "Right half: your settings as they were when you turned this on. Change something and watch the left half."],
  motion: ["Film frames", "Right half: the nearest real film frame instead of the made one. Needs Smooth motion on."],
  upscaler: ["Without AI", "Right half: the same picture enlarged without AI upscaling."],
};

/** The choice of what to compare with, for the pages it helps on. */
export function CompareBar({ modes }: { modes: Mode[] }) {
  const { settings, change } = useStore();
  const now = (settings.compare?.mode ?? "off") as Mode;
  const shown = modes.includes(now) ? modes : [...modes, now];
  return (
    <Group title="Compare on the screen">
      <Picks label="Compare with" value={now} options={shown.map((m) => [m, NAMES[m][0]])} onChange={(m) => change("compare.mode", m)} />
      <Note>{NAMES[now][1]}</Note>
    </Group>
  );
}

export function Compare() {
  const { settings, setSettings, toast } = useStore();
  const [saving, setSaving] = useState(false);
  const on = (settings.compare?.mode ?? "off") !== "off";
  const capture = () => {
    setSaving(true);
    postDownload("compare/capture", "kestrel-compare.png")
      .then((name) => toast("Saved " + name))
      .catch((e) => toast(errMsg(e)))
      .finally(() => setSaving(false));
  };
  const hold = () =>
    post<{ compare?: unknown }>("compare/hold")
      .then((r) => {
        if (r.compare) setSettings({ ...settings, compare: r.compare });
        toast("The right half now keeps these settings");
      })
      .catch((e) => toast(errMsg(e)));
  const paths = ["compare.layout", "compare.split", "compare.line"];
  return (
    <section className="pane">
      <CompareBar modes={["off", "original", "held", "motion", "upscaler"]} />
      {on && (
        <div className="buttons">
          <button type="button" className="btn ghost" onClick={hold}>Keep the settings of now as &ldquo;Before&rdquo;</button>
          <button type="button" className="btn ghost" onClick={capture} disabled={saving}>{saving ? "Saving…" : "Save as a picture"}</button>
        </div>
      )}
      <Advanced title="Layout" about="Two whole pictures, or one cut by a line">
        {/* The line can only be moved when one picture is cut. */}
        <Controls paths={settings.compare?.layout === "whole" ? paths.filter((p) => p !== "compare.split") : paths} />
        <Note>
          Both halves share the measured scene brightness and its timing. A comparison is never saved and costs a second
          picture render while it is on. A saved picture has no subtitles or menu in it.
        </Note>
      </Advanced>
    </section>
  );
}
