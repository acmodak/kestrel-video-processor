// SPDX-License-Identifier: GPL-3.0-or-later
// How long a picture takes from the source to the display, and where
// the time goes. Unlike the stage timings, these parts follow each other and
// add up to the total.
import { useStore } from "../store";

interface Part { id: string; ms: number; kind: "work" | "wait"; estimated: boolean }
export interface Delay { from: "card" | "kodi" | "film"; total_ms: number; worst_ms: number; parts: Part[] }

const NAMES: Record<string, [string, string]> = {
  receive: ["Frame arriving over HDMI", "The card passes a frame on once all of it has come in: about one source frame"],
  capture: ["Reading it from the capture card", "Copying the frame into memory the graphics card can reach"],
  pickup: ["Waiting its turn", "Until Kestrel's next step has time for it"],
  intake: ["Loading it onto the graphics card", "Upload and conversion"],
  hold: ["Looking ahead at the next frames", "Held so tone mapping and Motion can see what comes next. Motion does its work in this time. Short in game mode."],
  draw: ["Drawing the picture", "In-between frames, tone mapping, scaling and geometry"],
  queue: ["Waiting for the screen", "Finished pictures wait for the screen's next refresh."],
};
const ms = (v: number) => `${v < 10 ? v.toFixed(1) : v.toFixed(0)} ms`;

// Which setting a part comes from.
const SET_BY: Record<string, string> = {
  hold: "Tone mapping page: Frames to look ahead",
  queue: "Display page: Finished frames waiting for the screen",
};

const FROM: Record<Delay["from"], [string, string]> = {
  card: ["Picture delay", "From the source to the screen"],
  kodi: ["Kodi delay", "From Kodi showing a picture to the screen"],
  film: ["Time in Kestrel", "From the decoded frame to the screen. The film's sound is timed to match, so there is nothing to set"],
};

export function DelayCard() {
  const { status } = useStore();
  const d: Delay | null = status?.delay;
  if (!d)
    return (
      <div className="delay">
        <h4>Picture delay</h4>
        <p className="note">Shown while a picture is playing.</p>
      </div>
    );
  // Settings that are not in effect now would only mislead.
  const setBy: Record<string, string> = status?.game_mode
    ? { hold: "Game mode: as short as it goes", queue: "Game mode: as short as it goes" }
    : status?.lookahead_skipped
      ? { ...SET_BY, hold: "Look-ahead skipped: SDR or no tone mapping, and no Motion" }
      : d.from === "kodi" ? { queue: SET_BY.queue } : SET_BY;
  const [title, note] = FROM[d.from] || FROM.card;
  return (
    <div className="delay">
      <h4>{title}: {ms(d.total_ms)}</h4>
      <div className="delay-bar" aria-hidden="true">
        {d.parts.map((p) => (
          <span key={p.id} className={p.kind} style={{ flexGrow: Math.max(0, p.ms) }} title={`${NAMES[p.id]?.[0] || p.id}: ${ms(p.ms)}`} />
        ))}
      </div>
      <p className="note delay-key">
        <span className="delay-dot wait" aria-hidden="true" /> waiting <span className="delay-dot work" aria-hidden="true" /> working
      </p>
      {d.parts.map((p) => (
        <div className="delay-row" key={p.id} title={NAMES[p.id]?.[1]}>
          <span className={"delay-dot " + p.kind} aria-hidden="true" />
          <span className="load-name">{NAMES[p.id]?.[0] || p.id}{setBy[p.id] ? <small>{setBy[p.id]}</small> : null}</span>
          <small>{p.estimated ? "estimated" : ""}</small>
          <span className="load-val">{ms(p.ms)}</span>
        </div>
      ))}
      <p className="note">
        {note}. Average of the last 10 seconds; longest in the last minute: {ms(d.worst_ms)}.
        Your TV or projector adds its own delay, which Kestrel cannot see.
      </p>
    </div>
  );
}

/** What to set on the receiver, for sources whose sound does not go through Kestrel. */
export function DelayHint() {
  const { status } = useStore();
  const d: Delay | null = status?.delay;
  if (!d || d.from !== "card") return null; // Kestrel plays a film's sound itself
  return (
    <p className="note">
      Lip sync: the picture is about <b>{Math.round(d.total_ms)} ms</b> behind the source. Start with that as the
      audio delay on the receiver or processor, then add your screen's own delay by ear.
      It changes with Motion, game mode, the source's rate and the output's refresh rate.
    </p>
  );
}
