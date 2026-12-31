// SPDX-License-Identifier: GPL-3.0-or-later
import { useRef } from "react";
import { useStore } from "../store";
import { Controls, Group, Note, Row, Switch } from "../ui";
import { errMsg } from "../util";

const PATTERNS: Record<string, [string, string]> = {
  black_clipping: ["Black clipping", "Bars from 56 to 92 on black (64). Raise the display's brightness until 68 just shows, then lower it until 64 and below disappear."],
  white_clipping: ["White clipping", "Bars from 920 to 1016 on white (940). Lower contrast until the bars above 940 stay visible, or as far as the display allows."],
  grey_steps: ["Grey steps", "0 to 100 % in 5 % steps: each step distinct and neutral grey (no colour tint)."],
  grey_ramp: ["Grey ramp", "A smooth ramp (top) and the shadows 0 to 20 % stretched out (bottom): look for bands or steps."],
  colour_bars: ["Colour bars", "75 % bars over 100 % bars: white, yellow, cyan, green, magenta, red, blue."],
  colour_saturation: ["Colour saturation", "Red, green, blue, cyan, magenta, yellow from 0 to 100 % saturation at 75 % level."],
  sharpness: ["Sharpness", "Line pairs 1 to 4 pixels wide and a 1-pixel checkerboard: crisp lines, no halos, none missing."],
  framing: ["Framing", "A 1-pixel border at the very edge, lines at 2.5 % and 5 %, and a circle that should look round."],
  window: ["Window", "A 10 % window at the chosen level on black (for measuring or checking light output)."],
  full_field: ["Full field", "The whole screen at the chosen level (uniformity and the colour of white)."],
  hdr_highlights: ["HDR highlights", "Boxes from 100 to 10,000 nits, each with a slightly brighter centre: where the centre disappears, highlights are clipped. Always HDR10."],
};

// By what one is doing.
const TASKS: [string, string[]][] = [
  ["Set brightness and contrast on the display", ["black_clipping", "white_clipping"]],
  ["Check greys and colour", ["grey_steps", "grey_ramp", "colour_bars", "colour_saturation"]],
  ["Check sharpness and framing", ["sharpness", "framing"]],
  ["Measure light", ["window", "full_field"]],
  ["Check HDR", ["hdr_highlights"]],
];

export function Patterns() {
  const { settings, change, patch, toast } = useStore();
  const input = settings.input || {};
  const on = input.source === "patterns";
  const prev = useRef<string>(on ? "idle" : input.source);
  if (!on) prev.current = input.source;
  return (
    <>
      <Group title="On the screen">
        <Row name="Show patterns" help="In place of the picture, through tone mapping, the 3D LUT and geometry like a film">
          <Switch checked={on} label="Show patterns"
            onChange={(c) => change("input.source", c ? "patterns" : prev.current && prev.current !== "patterns" ? prev.current : "idle")} />
        </Row>
        <Controls paths={["input.pattern_signal", "input.pattern_level"]} />
      </Group>
      {TASKS.map(([task, keys]) => (
        <Group title={task} key={task}>
          <div className="list">
            {keys.map((k) => {
              const [name, help] = PATTERNS[k], showing = on && input.pattern === k;
              return (
                <div className="item" key={k}>
                  <span>
                    <b>{name}</b>
                    <small>{help}</small>
                  </span>
                  <button type="button" className={"btn" + (showing ? "" : " ghost")} aria-label={showing ? `${name} is showing` : `Show ${name}`}
                    onClick={() => patch({ input: { source: "patterns", pattern: k } }).catch((e) => toast(errMsg(e)))}>
                    {showing ? "Showing" : "Show"}
                  </button>
                </div>
              );
            })}
          </div>
        </Group>
      ))}
      <Note>
        Patterns are drawn at the output size, one pattern pixel per output pixel. Black-bar detection and contrast
        recovery are off while a pattern is shown. Turning patterns off goes back to the previous input; a film that was
        playing must be started again. For the shape of the picture on the screen, use the patterns on the Geometry page.
      </Note>
    </>
  );
}
