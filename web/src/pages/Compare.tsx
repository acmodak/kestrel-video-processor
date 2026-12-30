// SPDX-License-Identifier: GPL-3.0-or-later
// Side-by-side comparison on the projector: on the left the settings as they
// are now, on the right what to compare with. Live only, never saved.
import { useState } from "react";
import { post, postDownload } from "../api";
import { useStore } from "../store";
import { Controls, Group, Note } from "../ui";
import { errMsg } from "../util";

export function Compare() {
  const { settings, setSettings, toast } = useStore();
  const [saving, setSaving] = useState(false);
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
        toast("Held as the right half");
      })
      .catch((e) => toast(errMsg(e)));
  const paths = ["compare.mode", "compare.layout", "compare.split", "compare.line"];
  // The line can only be moved when one picture is cut.
  const shown = settings?.compare?.layout === "whole" ? paths.filter((p) => p !== "compare.split") : paths;
  return (
    <Group title="Compare (side by side)">
      <Controls paths={shown} />
      <div className="buttons">
        <button type="button" className="btn ghost" onClick={hold}>
          Hold current settings as the right half
        </button>
        <button type="button" className="btn ghost" onClick={capture}
          disabled={saving || (settings?.compare?.mode ?? "off") === "off"}>
          {saving ? "Saving…" : "Save as a picture"}
        </button>
      </div>
      <Note>
        Whole shows the full picture in both halves; split cuts one full-size picture. Left: the settings as you
        change them. Original: the right half is the film with tone mapping, look, debanding, 3D LUT and motion all off
        (on an SDR signal, highlights above the display peak then clip to white). Held: the right half keeps the settings from when compare
        was turned on (or Hold was pressed) for the tone curve, look, scaling and 3D LUT; both halves share the
        measured scene brightness and its timing. Motion: the right half shows the nearest real film frame instead of
        the made one (needs Motion on). Upscaler: the right half is the same picture enlarged by ewa_lanczossharp without AI
        upscaling. Save as a picture downloads both halves as they are on the screen now, without
        subtitles or the menu. A comparison is never saved and costs a second picture render while it is on.
      </Note>
    </Group>
  );
}
