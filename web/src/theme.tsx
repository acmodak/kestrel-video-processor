// SPDX-License-Identifier: GPL-3.0-or-later
// Light and dark themes. "auto" follows the system and changes with it.
import { useEffect, useState } from "react";

export type ThemeChoice = "auto" | "light" | "dark";
const KEY = "kestrel.theme";
const media = () => matchMedia("(prefers-color-scheme: light)");

function load(): ThemeChoice {
  try {
    const v = localStorage.getItem(KEY);
    return v === "light" || v === "dark" ? v : "auto";
  } catch {
    return "auto";
  }
}

function apply(choice: ThemeChoice) {
  const t = choice === "auto" ? (media().matches ? "light" : "dark") : choice;
  document.documentElement.dataset.theme = t;
}

export function useTheme(): [ThemeChoice, (c: ThemeChoice) => void] {
  const [choice, setChoice] = useState<ThemeChoice>(load);
  useEffect(() => {
    apply(choice);
    if (choice !== "auto") return;
    const m = media(), on = () => apply("auto");
    m.addEventListener("change", on);
    return () => m.removeEventListener("change", on);
  }, [choice]);
  return [
    choice,
    (c) => {
      setChoice(c);
      try {
        if (c === "auto") localStorage.removeItem(KEY);
        else localStorage.setItem(KEY, c);
      } catch {
        /* private mode: this visit only */
      }
    },
  ];
}

export function ThemePicker({ value, onChange }: { value: ThemeChoice; onChange: (c: ThemeChoice) => void }) {
  return (
    <label className="theme">
      <select aria-label="Theme" title="Theme: Auto follows this device's setting" value={value}
        onChange={(e) => onChange(e.target.value as ThemeChoice)}>
        <option value="auto">Auto theme</option>
        <option value="light">Light</option>
        <option value="dark">Dark</option>
      </select>
    </label>
  );
}
