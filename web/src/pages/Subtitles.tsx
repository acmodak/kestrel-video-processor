// SPDX-License-Identifier: GPL-3.0-or-later
import { useStore } from "../store";
import { Controls, Group, Note, Row } from "../ui";

interface Track { id: number; lang?: string; codec?: string; channels?: number; forced?: boolean; sdh?: boolean; external?: boolean; default?: boolean; title?: string }

function trackLabel(t: Track, audio = false) {
  const bits: string[] = [t.lang ? t.lang.toUpperCase() : "Unknown language"];
  if (t.codec) bits.push(t.codec);
  if (audio && t.channels) bits.push(t.channels === 8 ? "7.1" : t.channels === 6 ? "5.1" : t.channels + " ch");
  if (t.forced) bits.push("forced");
  if (t.sdh) bits.push("SDH");
  if (t.external) bits.push("file");
  if (t.default) bits.push("default");
  if (t.title) bits.push(t.title);
  return bits.join(" · ");
}

/** Sound and subtitles of the film that is playing. */
export function Tracks({ quiet }: { quiet?: boolean }) {
  const { settings, status, change } = useStore();
  const tr = status?.tracks || {};
  const playing = Array.isArray(tr.audio);
  const a = settings.audio || {}, s = settings.subtitles || {};
  const audioNow = playing ? (tr.audio as Track[]).find((t) => t.id === tr.audio_current) : undefined;
  const subNow = playing ? (tr.subtitles as Track[]).find((t) => t.id === tr.subtitle_current) : undefined;
  if (quiet && !playing) return null;
  return (
    <Group title="This film">
      {playing ? (
        <>
          <Row name="Audio track" help={"Now: " + (audioNow ? trackLabel(audioNow, true) : "none")}>
            <select aria-label="Audio track" value={a.track} onChange={(e) => change("audio.track", +e.target.value)}>
              <option value={-1}>Automatic (by language)</option>
              {(tr.audio as Track[]).map((t) => (
                <option key={t.id} value={t.id}>{trackLabel(t, true)}</option>
              ))}
            </select>
          </Row>
          <Row name="Subtitle track" help={"Now: " + (subNow ? trackLabel(subNow) : "none")}>
            <select aria-label="Subtitle track" value={s.track} onChange={(e) => change("subtitles.track", +e.target.value)}>
              <option value={-1}>Automatic (by language)</option>
              <option value={-2}>Off</option>
              {(tr.subtitles as Track[]).map((t) => (
                <option key={t.id} value={t.id}>{trackLabel(t)}</option>
              ))}
            </select>
          </Row>
          <Note>
            Changing the audio track restarts the film from the same point (a short pause). Choices here last for this
            film only. On the remote: <b>S</b> or Subtitle cycles subtitles, <b>A</b> cycles audio.
          </Note>
        </>
      ) : (
        <Note>No film is playing. Track choices appear here while one plays.</Note>
      )}
    </Group>
  );
}

export function Subtitles() {
  return (
    <>
      <Tracks />
      <Group title="Choosing">
        <Controls paths={["subtitles.mode", "subtitles.languages"]} />
      </Group>
      <Group title="Look">
        <Controls paths={["subtitles.scale", "subtitles.nits", "subtitles.placement", "subtitles.margin"]} />
      </Group>
      <Note>
        Subtitles are added after the picture is measured, so they never change the tone mapping. Text subtitles (SRT,
        ASS, WebVTT) and image subtitles (Blu-ray, DVD, DVB) are supported, and subtitle files next to the film
        (Film.en.srt, Film.en.forced.srt) are found automatically.
      </Note>
    </>
  );
}
