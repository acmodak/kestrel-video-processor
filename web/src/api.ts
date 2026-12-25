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

/** POST that answers with a file: hands it to the browser as a download. */
export async function postDownload(path: string, fallbackName: string): Promise<string> {
  const r = await fetch("/api/" + path, { method: "POST", headers: { "Content-Type": "application/json" }, body: "{}" });
  if (!r.ok) {
    const j = (await r.json().catch(() => null)) as { error?: string; auth?: boolean } | null;
    if (r.status === 401 && j?.auth) window.dispatchEvent(new Event("kestrel-sign-in"));
    throw new ApiError(j?.error || r.statusText, r.status);
  }
  const name = /filename="([^"]+)"/.exec(r.headers.get("Content-Disposition") || "")?.[1] || fallbackName;
  const a = document.createElement("a");
  a.href = URL.createObjectURL(await r.blob());
  a.download = name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 60000);
  return name;
}

export const post = <T = unknown>(path: string, body?: unknown) => api<T>(path, { method: "POST", body: body ?? {} });
export const del = <T = unknown>(path: string) => api<T>(path, { method: "DELETE" });
