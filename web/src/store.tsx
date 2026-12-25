// SPDX-License-Identifier: GPL-3.0-or-later
// Shared state: the engine's settings and schema, its live status, and toasts.
// Settings changes apply live (as in the engine): a control updates the page at
// once and sends a small patch after a short pause; the engine's answer (values
// as it applied them) replaces the local copy.
import { createContext, useCallback, useContext, useEffect, useMemo, useRef, useState, type ReactNode } from "react";
import { api, post } from "./api";
import { SignIn } from "./SignIn";
import { errMsg, patchFor, setPath, type Obj } from "./util";

export interface FieldSchema {
  type: "float" | "int" | "choice" | "bool" | "string" | "points8" | "grid" | "conv_grid" | "names" | "virtual_inputs";
  min?: number;
  max?: number;
  options?: string[];
  note?: string;
  paths?: string[];
}
export type Schema = Record<string, FieldSchema>;

interface Store {
  schema: Schema;
  settings: Obj;
  status: Obj | null;
  connected: boolean;
  setSettings: (s: Obj) => void;
  change: (path: string, value: unknown) => void;
  patch: (p: Obj) => Promise<Obj>;
  toast: (msg: string) => void;
  toastMsg: string;
}

const Ctx = createContext<Store | null>(null);
export const useStore = () => useContext(Ctx)!;

export function StoreProvider({ children }: { children: ReactNode }) {
  const [schema, setSchema] = useState<Schema | null>(null);
  const [settings, setSettings] = useState<Obj>({});
  const [status, setStatus] = useState<Obj | null>(null);
  const [connected, setConnected] = useState(false);
  const [toastMsg, setToastMsg] = useState("");
  const [signIn, setSignIn] = useState(false);
  const toastTimer = useRef<number>(0);
  const pending = useRef(new Map<string, number>());

  const toast = useCallback((msg: string) => {
    setToastMsg(msg);
    clearTimeout(toastTimer.current);
    toastTimer.current = window.setTimeout(() => setToastMsg(""), 2600);
  }, []);

  // With a password set, any call answered "sign in needed" shows the sign-in page.
  useEffect(() => {
    const on = () => setSignIn(true);
    addEventListener("kestrel-sign-in", on);
    return () => removeEventListener("kestrel-sign-in", on);
  }, []);

  // Schema and settings, retried until the engine answers.
  useEffect(() => {
    let stop = false;
    (async () => {
      while (!stop) {
        try {
          const a = await api<{ required: boolean; signed_in: boolean }>("auth");
          if (a.required && !a.signed_in) {
            setSignIn(true);
            return;
          }
          const [sc, st] = await Promise.all([api<Schema>("schema"), api<Obj>("settings")]);
          if (stop) return;
          setSchema(sc);
          setSettings(st);
          return;
        } catch {
          setConnected(false);
          await new Promise((r) => setTimeout(r, 1500));
        }
      }
    })();
    return () => {
      stop = true;
    };
  }, []);

  // Live status, four times a second (never two requests at once).
  useEffect(() => {
    let busy = false;
    const id = window.setInterval(async () => {
      if (busy || signIn) return;
      busy = true;
      try {
        setStatus(await api<Obj>("status"));
        setConnected(true);
      } catch {
        setConnected(false);
      }
      busy = false;
    }, 250);
    return () => clearInterval(id);
  }, [signIn]);

  const change = useCallback(
    (path: string, value: unknown) => {
      setSettings((s) => setPath(s, path, value));
      clearTimeout(pending.current.get(path));
      pending.current.set(
        path,
        window.setTimeout(async () => {
          try {
            setSettings(await post<Obj>("settings", patchFor(path, value)));
          } catch (e) {
            toast(errMsg(e));
          }
        }, 120),
      );
    },
    [toast],
  );

  const patch = useCallback(async (p: Obj) => {
    const s = await post<Obj>("settings", p);
    setSettings(s);
    return s;
  }, []);

  // Another virtual input was chosen elsewhere (on-screen menu, remote,
  // automation): its settings are now the ones in use.
  const inUse = status?.virtual_input?.id, shown = settings.input?.selected;
  useEffect(() => {
    if (inUse === undefined || shown === undefined || inUse === shown) return;
    const t = window.setTimeout(() => api<Obj>("settings").then(setSettings).catch(() => {}), 300);
    return () => clearTimeout(t);
  }, [inUse, shown]);

  // The same for an aspect lock, and when it ends with the film.
  const lk = status?.aspect_lock, set = settings.aspect;
  const lockDiffers = !!lk && !!set && (lk.lock !== set.lock || Math.abs(lk.ratio - set.lock_ratio) > 0.0005);
  useEffect(() => {
    if (!lockDiffers) return;
    const t = window.setTimeout(() => api<Obj>("settings").then(setSettings).catch(() => {}), 600);
    return () => clearTimeout(t);
  }, [lockDiffers]);

  const value = useMemo<Store | null>(
    () => (schema ? { schema, settings, status, connected, setSettings, change, patch, toast, toastMsg } : null),
    [schema, settings, status, connected, change, patch, toast, toastMsg],
  );
  if (signIn) return <SignIn />;
  if (!value)
    return (
      <div className="boot">
        <p>Waiting for the engine…</p>
      </div>
    );
  return <Ctx.Provider value={value}>{children}</Ctx.Provider>;
}

// Poll an API path while mounted.
export function usePoll<T>(path: string | null, everyMs: number, deps: unknown[] = []): [T | null, () => void] {
  const [data, setData] = useState<T | null>(null);
  const tick = useRef(0);
  const [n, setN] = useState(0);
  useEffect(() => {
    if (!path) return;
    let busy = false, stop = false;
    const run = async () => {
      if (busy || stop) return;
      busy = true;
      try {
        const d = await api<T>(path);
        if (!stop) setData(d);
      } catch {
        /* engine restarting */
      }
      busy = false;
    };
    run();
    const id = window.setInterval(run, everyMs);
    return () => {
      stop = true;
      clearInterval(id);
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [path, everyMs, n, ...deps]);
  return [data, () => setN(++tick.current)];
}
