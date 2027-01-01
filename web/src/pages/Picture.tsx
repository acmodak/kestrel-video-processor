// SPDX-License-Identifier: GPL-3.0-or-later
// Tone mapping, Motion, Display and Audio: the everyday settings first, the
// rest under Advanced. A setting that does nothing with the current choices is
// left out until it does.
import { useStore } from "../store";
import { Advanced, Control, Controls, Group, Note, Resolution } from "../ui";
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

export function Display() {
  const { settings } = useStore();
  const s = settings.scaling || {}, d = settings.display || {};
  return (
    <>
      <Group title="Your screen">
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

export function Audio() {
  return (
    <>
      <Group title="Sound">
        <Controls paths={["audio.passthrough", "audio.delay_ms", "audio.languages"]} />
      </Group>
      <Advanced about="Which output on the box">
        <Controls paths={["audio.device"]} />
      </Advanced>
    </>
  );
}
