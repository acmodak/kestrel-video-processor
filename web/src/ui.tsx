// SPDX-License-Identifier: GPL-3.0-or-later
// Building blocks shared by every page.
import { useEffect, useRef, useState, type ReactNode } from "react";
import { LABELS } from "./labels";
import { useStore } from "./store";
import { fmt, get, niceStep } from "./util";

export function Group({ title, children, id }: { title?: ReactNode; children: ReactNode; id?: string }) {
  return (
    <section className="group" id={id}>
      {title && <h3>{title}</h3>}
      {children}
    </section>
  );
}

export function Row({ name, help, children }: { name: ReactNode; help?: ReactNode; children?: ReactNode }) {
  return (
    <div className="row">
      <div className="lab">
        <span className="name">{name}</span>
        {help && <span className="help">{help}</span>}
      </div>
      <div className="ctl">{children}</div>
    </div>
  );
}

export const Note = ({ children }: { children: ReactNode }) => <p className="note">{children}</p>;

export function Switch({ checked, onChange, label }: { checked: boolean; onChange: (v: boolean) => void; label?: string }) {
  return (
    <label className="switch">
      <input type="checkbox" checked={!!checked} aria-label={label} onChange={(e) => onChange(e.target.checked)} />
      <span />
    </label>
  );
}

export function Seg<T extends string>({ value, options, onChange, wide, label }: {
  value: T; options: [T, ReactNode][]; onChange: (v: T) => void; wide?: boolean; label?: string;
}) {
  return (
    <div className={"seg" + (wide ? " wide" : "")} role="group" aria-label={label}>
      {options.map(([v, t]) => (
        <button key={v} type="button" aria-pressed={v === value} onClick={() => onChange(v)}>
          {t}
        </button>
      ))}
    </div>
  );
}

// A button that needs a second click within three seconds (resets, restores).
export function ConfirmButton({ label, confirm = "Click again to confirm", onConfirm, className = "btn ghost" }: {
  label: string; confirm?: string; onConfirm: () => void; className?: string;
}) {
  const [armed, setArmed] = useState(false);
  const t = useRef<number>(0);
  useEffect(() => () => clearTimeout(t.current), []);
  return (
    <button
      type="button"
      className={className + (armed ? " armed" : "")}
      onClick={() => {
        if (armed) {
          setArmed(false);
          onConfirm();
          return;
        }
        setArmed(true);
        t.current = window.setTimeout(() => setArmed(false), 3000);
      }}
    >
      {armed ? confirm : label}
    </button>
  );
}

// A number box that edits locally and commits on Enter / leaving the box.
export function NumberBox({ value, min, max, step, onCommit, label, width }: {
  value: number; min?: number; max?: number; step?: number; onCommit: (v: number) => void; label?: string; width?: number;
}) {
  const [text, setText] = useState(fmt(value));
  const focused = useRef(false);
  useEffect(() => {
    if (!focused.current) setText(fmt(value));
  }, [value]);
  const commit = () => {
    const v = Number(text);
    if (Number.isFinite(v)) onCommit(v);
    else setText(fmt(value));
  };
  return (
    <input
      type="number"
      aria-label={label}
      value={text}
      min={min}
      max={max}
      step={step}
      style={width ? { width } : undefined}
      onFocus={() => (focused.current = true)}
      onBlur={() => {
        focused.current = false;
        commit();
      }}
      onKeyDown={(e) => e.key === "Enter" && (e.target as HTMLInputElement).blur()}
      onChange={(e) => setText(e.target.value)}
    />
  );
}

// A text box that commits on Enter / leaving it (paths, hosts, languages).
export function TextBox({ value, onCommit, placeholder, label, inputMode }: {
  value: string; onCommit: (v: string) => void; placeholder?: string; label?: string; inputMode?: "numeric" | "text";
}) {
  const [text, setText] = useState(value ?? "");
  const focused = useRef(false);
  useEffect(() => {
    if (!focused.current) setText(value ?? "");
  }, [value]);
  return (
    <input
      type="text"
      aria-label={label}
      value={text}
      placeholder={placeholder}
      inputMode={inputMode}
      onFocus={() => (focused.current = true)}
      onBlur={() => {
        focused.current = false;
        if (text !== value) onCommit(text);
      }}
      onKeyDown={(e) => e.key === "Enter" && (e.target as HTMLInputElement).blur()}
      onChange={(e) => setText(e.target.value)}
    />
  );
}

export const labelOf = (path: string): [string, string | undefined] => {
  const l = LABELS[path];
  return l ? [l[0], l[1]] : [path.split(".").pop()!.replace(/_/g, " "), undefined];
};

// Rates offered as a list of standard display rates instead of a slider. The
// engine picks the best mode the display really has (59.94 for 23.976 films,
// and so on); 0 means automatic.
const STANDARD_HZ = [24, 25, 30, 48, 50, 59.94, 60, 72, 90, 100, 119.88, 120, 144, 240];
const RATE_PATHS: Record<string, string> = {
  "interp.target_hz": "Whole multiples of the source only",
  "display.refresh_hz": "From the source",
};

function RateSelect({ path, name, value }: { path: string; name: string; value: number }) {
  const { change } = useStore();
  const raw = +(value ?? 0);
  // The engine keeps a float: 59.94 comes back as 59.939998...
  const std = STANDARD_HZ.find((h) => Math.abs(h - raw) < 0.005);
  const v = raw === 0 ? 0 : std ?? Math.round(raw * 1000) / 1000;
  const known = v === 0 || std !== undefined;
  return (
    <select aria-label={name} value={String(v)} onChange={(e) => change(path, +e.target.value)}>
      <option value="0">{RATE_PATHS[path]}</option>
      {STANDARD_HZ.map((h) => (
        <option key={h} value={String(h)}>{h} Hz</option>
      ))}
      {!known && <option value={String(v)}>{v} Hz (not a standard rate)</option>}
    </select>
  );
}

// One setting, drawn from the engine's schema (type, range, choices).
export function Control({ path }: { path: string }) {
  const { schema, settings, change } = useStore();
  const sc = schema[path];
  const v = get(settings, path);
  const [name, help] = labelOf(path);
  let ctl: ReactNode = "–";
  if (path in RATE_PATHS && sc) ctl = <RateSelect path={path} name={name} value={v} />;
  else if (sc?.type === "bool") ctl = <Switch checked={!!v} label={name} onChange={(c) => change(path, c)} />;
  else if (sc?.type === "choice")
    ctl = (
      <select aria-label={name} value={v} onChange={(e) => change(path, e.target.value)}>
        {sc.options!.map((o) => (
          <option key={o} value={o}>
            {o.replace(/_/g, " ")}
          </option>
        ))}
      </select>
    );
  else if (sc?.type === "float" || sc?.type === "int") {
    const step = sc.type === "int" ? 1 : niceStep(sc.min!, sc.max!);
    ctl = (
      <>
        <input type="range" aria-label={name} min={sc.min} max={sc.max} step={step} value={v ?? 0}
          onChange={(e) => change(path, +e.target.value)} />
        <NumberBox value={v} min={sc.min} max={sc.max} step={step} label={name} onCommit={(n) => change(path, n)} />
      </>
    );
  } else if (sc?.type === "string") ctl = <TextBox value={v || ""} label={name} onCommit={(s) => change(path, s)} />;
  return (
    <Row name={name} help={help}>
      {ctl}
    </Row>
  );
}

export function Controls({ paths }: { paths: string[] }) {
  return (
    <>
      {paths.map((p) => (
        <Control key={p} path={p} />
      ))}
    </>
  );
}
