// SPDX-License-Identifier: GPL-3.0-or-later
// Pages that are plain lists of settings, drawn from the engine's schema.
import { post } from "../api";
import { useStore } from "../store";
import { Controls, Group, Note } from "../ui";
import { errMsg } from "../util";

export type Groups = [string, string[]][];

export function GroupsPage({ groups, children }: { groups: Groups; children?: React.ReactNode }) {
  return (
    <>
      {groups.map(([title, paths]) => (
        <Group key={title} title={title}>
          <Controls paths={paths} />
        </Group>
      ))}
      {children}
    </>
  );
}

// A remote for the on-screen menu (also the way to reach it with the direct
// display output, which has no keyboard of its own).
export function Remote() {
  const { toast } = useStore();
  const key = (k: string) => post("key/" + k).catch((e) => toast(errMsg(e)));
  const B = ({ k, children, cls = "" }: { k: string; children: React.ReactNode; cls?: string }) => (
    <button type="button" className={"btn ghost " + cls} onClick={() => key(k)}>
      {children}
    </button>
  );
  return (
    <Group title="Remote">
      <div className="remote">
        <div>
          <B k="menu">Menu</B>
          <B k="info">Info</B>
        </div>
        <div>
          <B k="up">↑</B>
        </div>
        <div>
          <B k="left">←</B>
          <B k="ok" cls="ok">OK</B>
          <B k="right">→</B>
        </div>
        <div>
          <B k="down">↓</B>
        </div>
        <div>
          <B k="back">Back</B>
        </div>
      </div>
      <Note>
        Works the on-screen menu on the projector while a film plays. With the menu closed, the arrows seek, OK
        pauses and Back stops, as on a real remote.
      </Note>
    </Group>
  );
}
