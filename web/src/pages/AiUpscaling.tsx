// SPDX-License-Identifier: GPL-3.0-or-later
// What AI upscaling is doing now: working and its cost, not needed, or why it
// was switched off.
import { useStore } from "../store";
import { Group, Note } from "../ui";

export interface AiStatus { setting?: string; model?: string; state?: string; reason?: string; gpu_ms?: number; limit_ms?: number }

/** One line for the current state; "" when AI upscaling is off. */
export function aiText(a: AiStatus | undefined): string {
  if (!a?.setting || a.setting === "off") return "";
  const why = a.reason ? `: ${a.reason}` : "";
  if (a.state === "active")
    return `${a.model}: working${a.gpu_ms ? `, ${a.gpu_ms.toFixed(1)} ms of GPU time per film frame` : ""}`;
  if (a.state === "failed" || a.state === "too_slow") return `Switched off for this film${why}`;
  return `Not used now${why}`;
}

export function AiUpscaling() {
  const { status } = useStore();
  const text = aiText(status?.ai_upscaling);
  if (!text) return null;
  return (
    <Group title="AI upscaling">
      <Note>{text}</Note>
    </Group>
  );
}
