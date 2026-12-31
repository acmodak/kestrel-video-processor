// SPDX-License-Identifier: GPL-3.0-or-later
// Building blocks shared by every page.
import { useEffect, useRef, useState, type ReactNode } from "react";
import { LABELS, OPTIONS } from "./labels";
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

// Settings that are set once or rarely, closed until asked for. `about` says
// what is inside; `now` lists what in there is in effect and worth knowing.
export function Advanced({ title = "Advanced", about, now, open: start = false, children }: {
  title?: string; about: string; now?: string; open?: boolean; children: ReactNode;
}) {
  const [open, setOpen] = useState(start);
  return (
    <section className={"advanced" + (open ? " open" : "")}>
      <button type="button" className="advanced-h" aria-expanded={open} onClick={() => setOpen(!open)}>
        <span className="advanced-arrow" aria-hidden="true">›</span>
        <b>{title}</b>
        <span>{about}</span>
      </button>
      {now && <p className="advanced-now">{now}</p>}
      {open && children}
    </section>
  );
}

// A few choices side by side, each with a line that says what it does.
export function Cards<T extends string>({ value, options, onChange, label }: {
  value: T; options: [T, string, string][]; onChange: (v: T) => void; label: string;
}) {
  return (
    <div className="cards" role="group" aria-label={label}>
      {options.map(([v, name, help]) => (
        <button key={v} type="button" className="card" aria-pressed={v === value} onClick={() => onChange(v)}>
          <b>{name}</b>
          <small>{help}</small>
        </button>
      ))}
    </div>
  );
}

// Short choices in a row.
export function Picks<T extends string | number>({ value, options, onChange, label }: {
  value: T | null; options: [T, ReactNode][]; onChange: (v: T) => void; label: string;
}) {
  return (
    <div className="picks" role="group" aria-label={label}>
      {options.map(([v, name]) => (
        <button key={v} type="button" className="pick" aria-pressed={v === value} onClick={() => onChange(v)}>{name}</button>
      ))}
    </div>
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

// Numbers that are typed, not slid: addresses, ports and places in a list.
const TYPED = new Set(["projector.port", "calibration.generator_port", "input.decklink_device",
  "projector.memory_narrow", "projector.memory_medium", "projector.memory_wide"]);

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
            {OPTIONS[path]?.[o] ?? o.replace(/_/g, " ")}
          </option>
        ))}
      </select>
    );
  else if (sc?.type === "float" || sc?.type === "int") {
    const step = sc.type === "int" ? 1 : niceStep(sc.min!, sc.max!);
    const box = <NumberBox value={v} min={sc.min} max={sc.max} step={step} label={name} onCommit={(n) => change(path, n)} />;
    ctl = TYPED.has(path) ? box : (
      <>
        <input type="range" aria-label={name} min={sc.min} max={sc.max} step={step} value={v ?? 0}
          onChange={(e) => change(path, +e.target.value)} />
        {box}
      </>
    );
  } else if (sc?.type === "string") ctl = <TextBox value={v || ""} label={name} onCommit={(s) => change(path, s)} />;
  return (
    <Row name={name} help={help}>
      {ctl}
    </Row>
  );
}

// The output size: the usual ones by name, any other typed.
const SIZES: [number, number, string][] = [[3840, 2160, "4K"], [1920, 1080, "1080p"], [4096, 2160, "4K DCI"], [7680, 4320, "8K"], [1280, 720, "720p"]];
export function Resolution() {
  const { settings, patch, toast } = useStore();
  const w = +settings.display?.width || 0, h = +settings.display?.height || 0;
  const at = SIZES.findIndex(([a, b]) => a === w && b === h);
  const [own, setOwn] = useState(at < 0);
  const set = (width: number, height: number) =>
    patch({ display: { width, height } }).catch((e) => toast(e instanceof Error ? e.message : String(e)));
  return (
    <Row name="Largest picture size" help="With Enlarge off, smaller films switch the display to their own size">
      <select aria-label="Largest picture size" value={own || at < 0 ? "own" : at}
        onChange={(e) => {
          if (e.target.value === "own") return setOwn(true);
          setOwn(false);
          const [a, b] = SIZES[+e.target.value];
          set(a, b);
        }}>
        {SIZES.map(([a, b, n], i) => <option key={n} value={i}>{n} ({a} × {b})</option>)}
        <option value="own">Another size</option>
      </select>
      {(own || at < 0) && (
        <>
          <NumberBox value={w} label="Width" onCommit={(v) => set(Math.round(v), h)} />
          <span aria-hidden="true">×</span>
          <NumberBox value={h} label="Height" onCommit={(v) => set(w, Math.round(v))} />
        </>
      )}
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
