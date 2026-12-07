// SPDX-License-Identifier: GPL-3.0-or-later
// Recent log lines of the engine and of the web UI server, newest first.
// Polls /api/logs with a cursor per log, so only new lines travel.
import { useEffect, useMemo, useRef, useState } from "react";
import { api } from "../api";
import { useStore } from "../store";
import { errMsg } from "../util";
import { Controls, Group, Note, Row, Seg, Switch } from "../ui";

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
      <Group title="Engine logging">
        <Controls paths={["log_level"]} />
        <Note>
          Debug shows every decision (motion pairs, tone, FFmpeg's own messages) and is meant for chasing a problem;
          info is the everyday level. The change applies at once.
        </Note>
      </Group>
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
        <Note>
          On the box the full history is in the journal: <code>journalctl -u kestreld -u kestrel-ui</code>, and{" "}
          <code>-p warning</code> shows only problems.
        </Note>
      </Group>
    </>
  );
}
