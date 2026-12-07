// SPDX-License-Identifier: GPL-3.0-or-later
// The REST API of kestrel-ui (ui/kestrel_ui/server.py). Paths are relative to
// /api/. Errors come back as {"error": "..."} and are thrown as Error.

export class ApiError extends Error {
  constructor(message: string, readonly status: number) {
    super(message);
  }
}

// eslint-disable-next-line @typescript-eslint/no-explicit-any
export async function api<T = any>(path: string, opts: { method?: string; body?: unknown; raw?: Blob } = {}): Promise<T> {
  const init: RequestInit = { method: opts.method || (opts.body !== undefined || opts.raw ? "POST" : "GET") };
  if (opts.raw) init.body = opts.raw;
  else if (opts.body !== undefined) {
    init.body = JSON.stringify(opts.body);
    init.headers = { "Content-Type": "application/json" };
  }
  const r = await fetch("/api/" + path, init);
  let j: unknown = null;
  try {
    j = await r.json();
  } catch {
    /* empty or not JSON */
  }
  if (r.status === 401 && (j as { auth?: boolean } | null)?.auth) window.dispatchEvent(new Event("kestrel-sign-in"));
  if (!r.ok) throw new ApiError((j as { error?: string } | null)?.error || r.statusText, r.status);
  return j as T;
}

export const post = <T = unknown>(path: string, body?: unknown) => api<T>(path, { method: "POST", body: body ?? {} });
export const del = <T = unknown>(path: string) => api<T>(path, { method: "DELETE" });
