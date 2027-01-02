// SPDX-License-Identifier: GPL-3.0-or-later
// Tone mapping, Motion, Display and Audio: the everyday settings first, the
// rest under Advanced. A setting that does nothing with the current choices is
// left out until it does.
import { useStore } from "../store";
import { Advanced, Control, Controls, Group, labelOf, Note, Resolution, Row, Switch } from "../ui";
import { errMsg, type Obj } from "../util";
import { AiUpscaling } from "./AiUpscaling";
import { CompareBar } from "./Compare";

export function Tone() {
  const { settings } = useStore();
  const curve = settings.tonemap?.curve;
  const byCurve = curve === "kestrel" ? ["tonemap.scene_target", "tonemap.knee", "tonemap.steepness"]
    : curve === "bt2390" || curve === "spline" ? ["tonemap.knee_offset"] : [];
  return (
    <>
      <Group title="Everyday">
        <Controls paths={["tonemap.enabled", "tonemap.brightness", "look.shadows", "look.contrast", "look.saturation", "look.highlight_desat"]} />
      </Group>
      <CompareBar modes={["off", "original", "held"]} />
      <Advanced about="Curve, measuring, timing">
        <Group title="Curve">
          <Controls paths={["tonemap.curve", ...byCurve, "tonemap.contrast_recovery", "look.gamut_compress"]} />
        </Group>
        <Group title="Measuring">
          <Controls paths={["tonemap.percentile", "tonemap.min_peak_nits", "tonemap.max_peak_nits", "tonemap.bright_area_limit"]} />
        </Group>
        <Group title="Timing">
          <Controls paths={["tonemap.lookahead_frames", "tonemap.lookahead_auto", "tonemap.smoothing_frames", "tonemap.target_speed", "tonemap.target_hold"]} />
        </Group>
        <Group title="Finding cuts">
          <Controls paths={["tonemap.scene_low", "tonemap.scene_high", "tonemap.scene_window_frames", "tonemap.scene_memory_s"]} />
        </Group>
      </Advanced>
    </>
  );
}

export function Motion() {
  const { settings, status } = useStore();
  const i = settings.interp || {};
  const est = i.flow_backend;
  return (
    <>
      <Group title="Everyday">
        <Controls paths={["interp.enabled", "interp.strength", "interp.target_hz", "interp.adapt_seconds"]} />
        {i.adapt_seconds > 0 && <Control path="interp.adapt_whole" />}
        {i.strength < 1 && <Control path="interp.even_motion" />}
        <Control path="interp.even_film" />
        <Control path="input.game_mode" />
        {status?.game_mode && <Note>Game mode is on now, so no frames are made.</Note>}
      </Group>
      <CompareBar modes={["off", "motion", "original"]} />
      <Advanced about="How motion is found, safeguards">
        <Group title="Finding the motion">
          <Controls paths={["interp.mode", "interp.flow_backend",
            ...(est === "auto" || est === "tensorrt" ? ["interp.model_path"] : []),
            ...(est === "auto" || est === "ncnn" ? ["interp.ncnn_model_path"] : []),
            "interp.flow_width"]} />
        </Group>
        <Group title="Safeguards">
          <Controls paths={["interp.occlusion_mask", "interp.confidence", "interp.scene_cut", "interp.still_px", "interp.flow_fail", "interp.cut_match"]} />
        </Group>
      </Advanced>
    </>
  );
}

interface SoundPorts { ports: { device: string; screen: string }[]; lit: string[]; screens?: string[] }

/** Which connected screen shows the picture. Direct display output only. */
function PictureScreen() {
  const { settings, status, patch, toast } = useStore();
  const screens = (status?.sound_ports as SoundPorts | null | undefined)?.screens || [];
  const now: string = status?.output?.display || "";
  if (!now) return null;
  const all = screens.includes(now) ? screens : [now, ...screens];
  const wanted: string = settings.output?.display_name || "";
  const value = wanted || now;
  return (
    <>
      <Row name={labelOf("output.display_name")[0]} help={labelOf("output.display_name")[1]}>
        <select aria-label={labelOf("output.display_name")[0]} value={value}
          onChange={(e) => void patch({ output: { display_name: e.target.value } }).catch((x) => toast(errMsg(x)))}>
          {!all.includes(value) && <option value={value}>{`${value} (not connected)`}</option>}
          {all.map((n) => <option key={n} value={n}>{n}</option>)}
        </select>
      </Row>
      {value !== now && <Note>The picture is still on {now}. Press Save, then restart Kestrel under Services.</Note>}
    </>
  );
}

export function Display() {
  const { settings } = useStore();
  const s = settings.scaling || {}, d = settings.display || {};
  return (
    <>
      <Group title="Your screen">
        <PictureScreen />
        <Controls paths={["display.output", "display.peak_nits", "display.black_nits",
          ...(d.output === "hdr10" ? [] : ["display.gamma"]), "display.primaries"]} />
      </Group>
      <Group title="Size and rate">
        <Resolution />
        <Controls paths={["display.refresh_hz", "scaling.upscale"]} />
        {s.upscale ? (
          <Controls paths={["scaling.ai_upscaler", ...(s.ai_upscaler === "file" ? ["scaling.ai_shader_path"] : [])]} />
        ) : (
          <Note>Turn on Enlarge in Kestrel to use AI upscaling.</Note>
        )}
      </Group>
      <AiUpscaling />
      {s.upscale && s.ai_upscaler !== "off" && <CompareBar modes={["off", "upscaler", "original"]} />}
      <Advanced about="Scaling filters, frames waiting">
        <Controls paths={["scaling.upscaler", "scaling.downscaler", "scaling.antiringing", "scaling.deband", "output.queue_frames"]} />
      </Advanced>
    </>
  );
}


/** Which HDMI port the sound goes to, and lighting the one to a receiver. */
function SoundOutput() {
  const { settings, status, patch, toast } = useStore();
  const info = status?.sound_ports as SoundPorts | null | undefined;
  const device: string = settings.audio?.device || "";
  const light = !!settings.audio?.light_ports;
  const send = (p: Obj) => void patch(p).catch((e) => toast(errMsg(e)));
  const ports = info?.ports || [];
  const active = ports.filter((p) => p.screen);
  // Two screens of one model have one name: add the port's number then.
  const nameOf = (p: { device: string; screen: string }) =>
    active.filter((q) => q.screen === p.screen).length > 1 ? `${p.screen} (sound port ${p.device.split("DEV=")[1]})` : p.screen;
  const known = ports.some((p) => p.device === device);
  // By name, as the engine does: the numbers move when screens come and go.
  const screen: string = settings.audio?.screen || "";
  const named = active.filter((p) => p.screen === screen);
  const value = named.length === 1 ? named[0].device : device;
  const gone = screen && !named.length;
  // With a second screen connected, the picture must keep to this one.
  const setLight = (on: boolean) =>
    send({ audio: { light_ports: on }, ...(on && status?.output?.display ? { output: { display_name: status.output.display } } : {}) });
  return (
    <Group title="Where the sound goes">
      {info && (
        <Row name={labelOf("audio.light_ports")[0]} help={labelOf("audio.light_ports")[1]}>
          <Switch checked={light} onChange={setLight} label={labelOf("audio.light_ports")[0]} />
        </Row>
      )}
      {info && light && (
        <Note>{info.lit.length ? `On: ${info.lit.join(", ")}.` : "No other connected port found yet. Is the receiver on, and its cable in?"}</Note>
      )}
      {active.length > 0 && (
        <Row name="Send it to">
          <select aria-label="Send the sound to" value={gone ? "gone" : value}
            onChange={(e) => send({ audio: { device: e.target.value, screen: active.find((p) => p.device === e.target.value)?.screen || "" } })}>
            {gone ? <option value="gone">{`${screen} (not there now)`}</option>
              : !active.some((p) => p.device === value) && <option value={value}>{known ? `${value} (nothing active)` : value || "not set"}</option>}
            {active.map((p) => <option key={p.device} value={p.device}>{nameOf(p)}</option>)}
          </select>
        </Row>
      )}
    </Group>
  );
}

export function Audio() {
  return (
    <>
      <SoundOutput />
      <Group title="Sound">
        <Controls paths={["audio.passthrough", "audio.delay_ms", "audio.languages"]} />
      </Group>
      <Advanced about="Names typed by hand">
        <Controls paths={["audio.screen", "audio.device", "output.display_name"]} />
      </Advanced>
    </>
  );
}
