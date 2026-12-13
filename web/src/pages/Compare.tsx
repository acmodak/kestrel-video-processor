// SPDX-License-Identifier: GPL-3.0-or-later
// Split-screen comparison on the projector: left of the line the settings as
// they are now, right of it what to compare with. Live only, never saved.
import { post } from "../api";
import { useStore } from "../store";
import { Controls, Group, Note } from "../ui";
import { errMsg } from "../util";

export function Compare() {
  const { settings, setSettings, toast } = useStore();
  const hold = () =>
    post<{ compare?: unknown }>("compare/hold")
      .then((r) => {
        if (r.compare) setSettings({ ...settings, compare: r.compare });
        toast("Held as the right half");
      })
      .catch((e) => toast(errMsg(e)));
  return (
    <Group title="Compare (split screen)">
      <Controls paths={["compare.mode", "compare.split", "compare.line"]} />
      <div className="buttons">
        <button type="button" className="btn ghost" onClick={hold}>
          Hold current settings as the right half
        </button>
      </div>
      <Note>
        Left of the line: the settings as you change them. Held: the right half keeps the settings from when compare
        was turned on (or Hold was pressed) for the tone curve, look, scaling and 3D LUT; both halves share the
        measured scene brightness and its timing. Motion: the right half shows the nearest real film frame instead of
        the made one (needs Motion on). A comparison is never saved and costs a second picture render while it is on.
      </Note>
    </Group>
  );
}
