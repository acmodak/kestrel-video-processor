// SPDX-License-Identifier: GPL-3.0-or-later
// Recent log lines of the engine and of the web UI server, newest first.
// Polls /api/logs with a cursor per log, so only new lines travel.
import { useEffect, useMemo, useRef, useState } from "react";
import { api, post } from "../api";
import { useStore } from "../store";
import { errMsg } from "../util";
import { Advanced, Controls, Group, Note, NumberBox, Row, Seg, Switch } from "../ui";

interface Line { seq: number; time: number; level: string; module: string; message: string }
interface Reply {
  engine: Line[]; ui: Line[]; engine_last: number; ui_last: number; level: string; engine_error?: string;
}
type Shown = Line & { src: "engine" | "ui"; key: string };

const KEEP = 3000;
const RANK: Record<string, number> = { debug: 0, info: 1, warn: 2, error: 3 };
const LEVELS = ["debug", "info", "warn", "error"] as const;
const SOURCES = ["both", "engine", "ui"] as const;
const SOURCE_NAMES: Record<string, string> = { both: "Both", engine: "Engine", ui: "Web UI" };

const clock = (t: number) => {
  const d = new Date(t * 1000);
  const p = (n: number, w = 2) => String(n).padStart(w, "0");
  return `${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}.${p(d.getMilliseconds(), 3)}`;
};

interface Files {
  config: { folder: string; keep_days: number; compress: boolean };
  today_bytes: number; waiting: string[]; dir: string;
  last_move: { at: string; file: string; error: string };
}

const size = (b: number) => (b < 1024 * 1024 ? `${Math.round(b / 1024)} KB` : `${(b / 1024 / 1024).toFixed(1)} MB`);

// Daily log files: where yesterday's log goes (or that it is deleted).
function DailyFiles() {
  const { toast } = useStore();
  const [info, setInfo] = useState<Files | null>(null);
  const [folder, setFolder] = useState("");
  const load = () => api<Files>("logs/files").then((r) => { setInfo(r); setFolder(r.config.folder); }).catch(() => setInfo(null));
  useEffect(() => { load(); }, []);
  if (!info) return null;
  const save = async (patch: Partial<Files["config"]>) => {
    try {
      const r = await post<Files>("logs/files", { ...info.config, ...patch });
      setInfo(r);
      setFolder(r.config.folder);
      toast(r.config.folder ? "Daily log files go to " + r.config.folder : "Daily log files are deleted after the day");
    } catch (e) {
      toast(errMsg(e));
    }
  };
  const test = async () => {
    try {
      const r = await post<{ error: string }>("logs/files/test", { folder });
      toast(r.error || "Kestrel can write there");
    } catch (e) {
      toast(errMsg(e));
    }
  };
  const moveNow = async () => {
    try {
      const r = await post<Files & { done: string[] }>("logs/files/move");
      setInfo(r);
      toast(r.done.length ? r.done.join("; ") : "No finished days waiting");
    } catch (e) {
      toast(errMsg(e));
    }
  };
  const c = info.config;
  const lm = info.last_move;
  return (
    <Group title="Daily log files">
      <Note>
        Every day's log (engine and web UI together) is written to a file. After midnight it is moved to the folder
        below; with no folder it is deleted (the journal on the box keeps its own history).
      </Note>
      <Row name="Move them to" help="A full path, e.g. a NAS share mounted on the box: /mnt/nas/kestrel-logs. Empty: delete after the day.">
        <input type="text" aria-label="Folder for daily log files" placeholder="(none: delete)" value={folder} onChange={(e) => setFolder(e.target.value)} />
        <button type="button" className="btn ghost" disabled={!folder} onClick={test}>Test</button>
        <button type="button" className="btn" disabled={folder === c.folder} onClick={() => save({ folder })}>Save</button>
      </Row>
      <Row name="Keep there for (days)" help="Kestrel's older files are removed from the folder; 0 keeps them all">
        <NumberBox value={c.keep_days} min={0} max={3650} step={1} label="Days to keep" onCommit={(v) => save({ keep_days: Math.round(v) })} />
      </Row>
      <Row name="Compress" help="gzip: about a tenth of the size">
        <Switch checked={c.compress} label="Compress" onChange={(v) => save({ compress: v })} />
      </Row>
      <Row name="Today so far" help={info.waiting.length ? `Waiting to be moved: ${info.waiting.join(", ")}` : undefined}>
        <span>{size(info.today_bytes)}</span>
        <button type="button" className="btn ghost" onClick={moveNow}>Move finished days now</button>
      </Row>
      {lm.file && (
        <Note>
          {lm.error ? `Last try (${lm.at}): ${lm.file} could not be moved: ${lm.error}. It waits on the box and is tried every hour for a week.`
            : `Last moved: ${lm.file} at ${lm.at}.`}
        </Note>
      )}
    </Group>
  );
}

export function Logs() {
  const [lines, setLines] = useState<Shown[]>([]);
  const [engineError, setEngineError] = useState("");
  const [paused, setPaused] = useState(false);
  const [min, setMin] = useState<(typeof LEVELS)[number]>("info");
  const [src, setSrc] = useState<(typeof SOURCES)[number]>("both");
  const [text, setText] = useState("");
  const cur = useRef({ engine: 0, ui: 0 });
  const { toast } = useStore();

  // Through fetch (not a plain link), so it carries the sign-in and works in the demo.
  const download = async () => {
    try {
      const r = await fetch("/api/logs/download");
      if (!r.ok) throw new Error(r.statusText);
      const name = /filename="([^"]+)"/.exec(r.headers.get("Content-Disposition") || "")?.[1] || "kestrel-logs.txt";
      const a = document.createElement("a");
      a.href = URL.createObjectURL(await r.blob());
      a.download = name;
      a.click();
      setTimeout(() => URL.revokeObjectURL(a.href), 10000);
    } catch (e) {
      toast(errMsg(e));
    }
  };

  useEffect(() => {
    if (paused) return;
    let stop = false, busy = false;
    const run = async () => {
      if (busy || stop) return;
      busy = true;
      try {
        const r = await api<Reply>(`logs?engine_after=${cur.current.engine}&ui_after=${cur.current.ui}`);
        if (stop) return;
        // A restarted engine counts from 1 again: fetch its lines from the start next time.
        const restarted = r.engine_last < cur.current.engine;
        cur.current = { engine: restarted ? 0 : r.engine_last, ui: r.ui_last };
        setEngineError(r.engine_error || "");
        const add: Shown[] = [
          ...r.engine.map((l) => ({ ...l, src: "engine" as const, key: "e" + l.seq + "-" + l.time })),
          ...r.ui.map((l) => ({ ...l, src: "ui" as const, key: "u" + l.seq })),
        ];
        if (add.length) setLines((old) => [...old, ...add].sort((a, b) => a.time - b.time).slice(-KEEP));
      } catch {
        /* the UI server restarting: try again */
      } finally {
        busy = false;
      }
    };
    run();
    const id = window.setInterval(run, 2000);
    return () => {
      stop = true;
      clearInterval(id);
    };
  }, [paused]);

  const shown = useMemo(() => {
    const t = text.trim().toLowerCase();
    return lines
      .filter((l) => (RANK[l.level] ?? 1) >= RANK[min] && (src === "both" || l.src === src) &&
        (!t || (l.module + " " + l.message).toLowerCase().includes(t)))
      .reverse();
  }, [lines, min, src, text]);

  const counts = useMemo(() => {
    const c = { warn: 0, error: 0 };
    for (const l of lines) if (l.level === "warn" || l.level === "error") c[l.level]++;
    return c;
  }, [lines]);

  return (
    <>
      <Group title="Recent lines">
        <Row name="Show" help={`${counts.error} errors and ${counts.warn} warnings among the last ${lines.length} lines`}>
          <Seg value={min} options={LEVELS.map((l) => [l, l === "debug" ? "All" : l === "info" ? "Info +" : l === "warn" ? "Problems" : "Errors"])}
            onChange={setMin} label="Lowest level shown" />
        </Row>
        <Row name="From">
          <Seg value={src} options={SOURCES.map((s) => [s, SOURCE_NAMES[s]])} onChange={setSrc} label="Log source" />
        </Row>
        <Row name="Containing">
          <input type="text" aria-label="Filter lines" placeholder="flow, ncnn, trigger …" value={text} onChange={(e) => setText(e.target.value)} />
        </Row>
        <Row name="Live" help={paused ? "Paused: new lines wait on the box" : "New lines every 2 seconds"}>
          <Switch checked={!paused} label="Live" onChange={(on) => setPaused(!on)} />
          <button type="button" className="btn ghost" onClick={download}>Download for a bug report</button>
        </Row>
        {engineError && <Note>The engine is not answering ({engineError}); the web UI's own lines are still shown.</Note>}
        <div className="logview" role="log" aria-live="off">
          {shown.length === 0 && <p className="note">Nothing to show with these filters.</p>}
          {shown.map((l) => (
            <div key={l.key} className={"logline lv-" + l.level}>
              <span className="lt">{clock(l.time)}</span>
              <span className="ll">{l.level}</span>
              <span className="lm" title={l.src === "ui" ? "web UI server" : "engine"}>{l.src === "ui" ? "ui·" + l.module : l.module}</span>
              <span className="lx">{l.message}</span>
            </div>
          ))}
        </div>
      </Group>
      <Group title="Engine logging">
        <Controls paths={["log_level", "log_debug_hours"]} />
        <Note>
          Debug shows every decision (motion pairs, tone, FFmpeg's own messages) and is meant for chasing a problem;
          info is the everyday level. The change applies at once.
        </Note>
      </Group>
      <Advanced about="Daily files, the box's own journal">
      <DailyFiles />
      <Group title="On the box">
        <Note>
          The full history is also in the journal: <code>journalctl -u kestreld -u kestrel-ui</code>, and{" "}
          <code>-p warning</code> shows only problems. Each module may log 50 lines a second at most (extra lines are
          counted, not written), and debug logging turns itself back to info after the hours set above.
        </Note>
      </Group>
      </Advanced>
    </>
  );
}
