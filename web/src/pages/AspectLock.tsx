// SPDX-License-Identifier: GPL-3.0-or-later
// Aspect lock: hold the picture to one shape whatever the film does.
import { useStore } from "../store";
import { Controls, Group, Note } from "../ui";
import { errMsg } from "../util";

const SHAPES = [1.78, 1.85, 2.0, 2.2, 2.35, 2.39, 2.4];

export function AspectLock() {
  const { settings, status, patch, toast } = useStore();
  const a = settings.aspect || {};
  const set = (p: Record<string, unknown>) => patch({ aspect: p }).catch((e) => toast(errMsg(e)));
  const now = status?.aspect;
  const B = ({ on, onClick, children }: { on: boolean; onClick: () => void; children: React.ReactNode }) => (
    <button type="button" className={"btn" + (on ? "" : " ghost")} aria-pressed={on} onClick={onClick}>
      {children}
    </button>
  );
  return (
    <Group title="Aspect lock">
      <div className="buttons">
        <B on={a.lock === "auto"} onClick={() => set({ lock: "auto" })}>Auto</B>
        <B on={a.lock === "widen"} onClick={() => set({ lock: "widen" })}>Widen only</B>
        <B on={false} onClick={() => set({ lock: "hold" })}>Lock current{now?.ratio ? ` (${now.ratio.toFixed(2)})` : ""}</B>
      </div>
      <div className="buttons">
        {SHAPES.map((r) => (
          <B key={r} on={a.lock === "ratio" && Math.abs(a.lock_ratio - r) < 0.004} onClick={() => set({ lock: "ratio", lock_ratio: r })}>
            {r.toFixed(2)}
          </B>
        ))}
      </div>
      <Controls paths={a.lock === "ratio" ? ["aspect.lock_ratio", "aspect.lock_keep"] : ["aspect.lock_keep"]} />
      <Note>
        Auto follows the film. Locked, the picture, the lens memory and the masking all keep one shape: IMAX scenes that
        open up are cut at the top and bottom. Widen only can go wider during a film but never narrower again. To see all
        of an IMAX film, lock its taller shape.
      </Note>
    </Group>
  );
}
