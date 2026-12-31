// SPDX-License-Identifier: GPL-3.0-or-later
// Kestrel's services and the box: state, restart, reboot.
import { useEffect, useRef, useState } from "react";
import { api, post } from "../api";
import { usePoll, useStore } from "../store";
import { ConfirmButton, Group, Note, Row } from "../ui";
import { ThemePicker, type ThemeChoice } from "../theme";
import { errMsg } from "../util";

interface Service {
  unit: string;
  label: string;
  installed: boolean;
  active: string;
  sub: string;
  enabled: boolean;
  since: number;
  restarts: number;
  pid: number;
}
interface SystemInfo {
  services: Service[];
  uptime_s: number;
  hostname: string;
  allowed: boolean;
  pending: string;
  error: string;
}
// Waiting for the web UI (or the whole box) to come back.
interface Waiting { what: "ui" | "reboot"; uiSince: number; uptime: number; started: number; down: boolean }

const ago = (s: number) => {
  if (s < 90) return `${Math.max(0, Math.round(s))} s`;
  if (s < 5400) return `${Math.round(s / 60)} min`;
  if (s < 172800) return `${(s / 3600).toFixed(s < 36000 ? 1 : 0)} h`;
  return `${Math.round(s / 86400)} days`;
};

function state(s: Service): [string, string] {
  if (!s.installed) return ["Not installed", "none"];
  const up = s.since ? ` for ${ago(Date.now() / 1000 - s.since)}` : "";
  switch (s.active) {
    case "active": return [`Running${up}`, "ok"];
    case "activating": return [s.sub === "auto-restart" ? "Restarting after a failure" : "Starting", "warn"];
    case "deactivating": return ["Stopping", "warn"];
    case "failed": return ["Failed", "bad"];
    default: return [s.enabled ? "Stopped" : "Off (not switched on)", "none"];
  }
}

export function System({ theme, setTheme }: { theme: ThemeChoice; setTheme: (c: ThemeChoice) => void }) {
  const { toast } = useStore();
  const [s, reload] = usePoll<SystemInfo>("system", 3000);
  const [waiting, setWaiting] = useState<Waiting | null>(null);
  const last = useRef<SystemInfo | null>(null);
  if (s) last.current = s;

  // While waiting: poll on our own (usePoll keeps the last answer when the
  // web UI is gone) until it answers again, and for a reboot, until the box
  // has started again.
  useEffect(() => {
    if (!waiting) return;
    const id = window.setInterval(async () => {
      try {
        const r = await api<SystemInfo>("system");
        const ui = r.services.find((x) => x.unit === "kestrel-ui");
        const back = waiting.what === "reboot" ? r.uptime_s < waiting.uptime : waiting.down || (ui?.since ?? 0) > waiting.uiSince;
        if (back) {
          setWaiting(null);
          toast(waiting.what === "reboot" ? "The box is back" : "The web UI is back");
          reload();
        } else if (r.error && !r.pending) {
          setWaiting(null);
          toast(r.error);
          reload();
        }
      } catch {
        if (!waiting.down) setWaiting({ ...waiting, down: true });
      }
    }, 2000);
    return () => clearInterval(id);
  }, [waiting, toast, reload]);

  if (!s) return null;
  const ui = s.services.find((x) => x.unit === "kestrel-ui");
  const wait = (what: Waiting["what"]) =>
    setWaiting({ what, uiSince: ui?.since ?? 0, uptime: s.uptime_s, started: Date.now(), down: false });

  const act = async (path: string, ok: string, then?: Waiting["what"]) => {
    try {
      await post("system/" + path);
      toast(ok);
      if (then) wait(then);
      window.setTimeout(reload, 800);
    } catch (e) {
      toast(errMsg(e));
    }
  };

  const slow = waiting && Date.now() - waiting.started > (waiting.what === "reboot" ? 300000 : 60000);
  return (
    <>
      {waiting && (
        <Group title={waiting.what === "reboot" ? "Rebooting" : "Restarting the web UI"}>
          <Note>
            {slow
              ? `Still waiting for ${s.hostname || "the box"}. If it doesn't come back, check it over SSH (journalctl -b -1 after a reboot).`
              : waiting.what === "reboot"
                ? "The box is restarting; this page reconnects by itself, usually within a minute or two."
                : "This page reconnects by itself in a few seconds."}
          </Note>
        </Group>
      )}
      {!s.allowed && (
        <Group title="Not set up yet">
          <Note>
            The box doesn't let the web UI restart services or reboot yet. That needs polkit and Kestrel's rule for it:
            update with <code>scripts/update.sh</code> (or the kestrel package), or on the box{" "}
            <code>sudo apt install polkitd</code> and copy <code>packaging/polkit/60-kestrel.rules</code> from the
            checkout to <code>/etc/polkit-1/rules.d/</code>.
          </Note>
        </Group>
      )}
      {s.error && !waiting && (
        <Group title="Last action">
          <Note>{s.error}</Note>
        </Group>
      )}
      <Group title="Kestrel's parts">
        {s.services.map((x) => {
          const [text, cls] = state(x);
          const running = x.active === "active" || x.active === "activating";
          return (
            <Row key={x.unit} name={x.label}
              help={<><span className={`svc ${cls}`}>{text}</span>
                {x.restarts > 0 ? ` · restarted by itself ${x.restarts}×` : ""}</>}>
              {x.installed && (
                <ConfirmButton label={running ? "Restart" : "Start"}
                  confirm={x.unit === "kestreld" ? "Click again: the picture stops for a few seconds" : "Click again to confirm"}
                  onConfirm={() => act(`restart/${x.unit}`, running ? `Restarting ${x.label}` : `Starting ${x.label}`,
                    x.unit === "kestrel-ui" ? "ui" : undefined)} />
              )}
            </Row>
          );
        })}
        <div className="buttons">
          <ConfirmButton label="Restart all of Kestrel" confirm="Click again: picture, Kodi and this page restart"
            onConfirm={() => act("restart-all", "Restarting Kestrel", "ui")} />
        </div>
        <Note>
          Restarting the engine stops the picture for a few seconds; Kodi restarts with it. Kodi is restarted by
          &ldquo;all&rdquo; only when it is switched on. Settings you haven&rsquo;t saved are lost.
        </Note>
      </Group>
      <Group title="This web page">
        <Row name="Colours" help="Kept in this browser. Auto follows the device">
          <ThemePicker value={theme} onChange={setTheme} />
        </Row>
      </Group>
      <Group title="The box">
        <Row name={s.hostname || "This box"} help={`Up for ${ago(s.uptime_s)}`}>
          <ConfirmButton label="Reboot" confirm="Click again to reboot the box"
            onConfirm={() => act("reboot", "Rebooting the box", "reboot")} />
        </Row>
        <Note>
          A reboot takes everything down for a minute or two, including SSH. Kestrel starts again by itself if it
          is switched on.
        </Note>
      </Group>
    </>
  );
}
