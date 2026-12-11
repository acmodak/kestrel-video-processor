// SPDX-License-Identifier: GPL-3.0-or-later
// Playback controls under the picture: where the film is, a bar to jump
// anywhere in it, skip buttons and play/pause. Shown while a file plays; a
// capture input has no length, so it gets none.
import { useEffect, useState } from "react";
import { post } from "../api";
import { useStore } from "../store";
import { errMsg } from "../util";

interface Playback {
  state: "idle" | "menu" | "playing" | "paused" | "ended";
  position: number;
  duration: number;
  can_seek: boolean;
  path: string;
}

/** 0:42, 12:05, 1:52:10. */
export function clock(s: number): string {
  const t = Math.max(0, Math.floor(s));
  const h = Math.floor(t / 3600), m = Math.floor((t % 3600) / 60), sec = t % 60;
  const mm = h ? String(m).padStart(2, "0") : String(m);
  return (h ? `${h}:` : "") + `${mm}:${String(sec).padStart(2, "0")}`;
}

const SKIPS: [number, string, string][] = [
  [-60, "−1 min", "Back one minute"],
  [-10, "−10 s", "Back 10 seconds"],
  [10, "+10 s", "Forward 10 seconds"],
  [60, "+1 min", "Forward one minute"],
];

export function Transport() {
  const { status, toast } = useStore();
  const pb = status?.playback as Playback | undefined;
  // While the bar is being dragged: where it is. After a jump: where it went,
  // until the engine's position catches up (so the bar doesn't jump back).
  const [drag, setDrag] = useState<number | null>(null);
  const [target, setTarget] = useState<{ to: number; at: number } | null>(null);

  useEffect(() => {
    if (target && pb && (Math.abs(pb.position - target.to) < 2 || Date.now() - target.at > 3000)) setTarget(null);
  }, [pb, target]);

  if (!pb || pb.state === "idle" || !(pb.duration > 0)) return null;
  const dur = pb.duration;
  const pos = drag ?? target?.to ?? pb.position;
  const can = pb.can_seek;

  const seek = (to: number) => {
    const t = Math.min(Math.max(0, to), Math.max(0, dur - 1));
    setTarget({ to: t, at: Date.now() });
    post("seek", { to: t }).catch((e) => {
      setTarget(null);
      toast(errMsg(e));
    });
  };
  const commit = () => {
    if (drag == null) return;
    seek(drag);
    setDrag(null);
  };
  const playPause = async () => {
    try {
      if (pb.state === "ended") {
        await post("seek", { to: 0 });
        await post("pause", { on: false });
      } else {
        await post("pause", { on: pb.state === "playing" });
      }
    } catch (e) {
      toast(errMsg(e));
    }
  };
  const name = pb.path ? pb.path.split("/").pop() : "";
  const playing = pb.state === "playing";

  return (
    <div className="transport">
      <div className="tp-line">
        <span className="tp-name" title={pb.path}>{name || "Playing"}</span>
        <span className="tp-time">
          {clock(pos)} <span className="tp-dur">/ {clock(dur)}</span>
        </span>
      </div>
      <input type="range" className="tp-bar" min={0} max={dur} step={dur > 120 ? 1 : 0.1} value={Math.min(pos, dur)} disabled={!can}
        aria-label="Position in the film" aria-valuetext={`${clock(pos)} of ${clock(dur)}`}
        onChange={(e) => setDrag(+e.target.value)}
        onPointerUp={commit} onKeyUp={commit} onBlur={commit} />
      <div className="tp-buttons">
        {SKIPS.slice(0, 2).map(([by, label, title]) => (
          <button key={by} type="button" className="btn ghost tp-btn" disabled={!can} title={title} aria-label={title}
            onClick={() => seek((target?.to ?? pb.position) + by)}>{label}</button>
        ))}
        <button type="button" className="btn tp-btn tp-play" onClick={playPause}
          title={playing ? "Pause" : pb.state === "ended" ? "Play again from the start" : "Play"}
          aria-label={playing ? "Pause" : "Play"}>
          {playing ? "❚❚" : "▶"}
        </button>
        {SKIPS.slice(2).map(([by, label, title]) => (
          <button key={by} type="button" className="btn ghost tp-btn" disabled={!can} title={title} aria-label={title}
            onClick={() => seek((target?.to ?? pb.position) + by)}>{label}</button>
        ))}
      </div>
      {!can && <p className="cap">This source can't jump; only play and pause work.</p>}
    </div>
  );
}
