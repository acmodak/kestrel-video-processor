// SPDX-License-Identifier: GPL-3.0-or-later
// Network shares: mount NFS exports and SMB shares, and give them to Kodi
// with a category.
import { useState } from "react";
import { del, post } from "../api";
import { usePoll, useStore } from "../store";
import { ConfirmButton, Group, Note, Row, Seg, Switch } from "../ui";
import { errMsg } from "../util";

type Kind = "nfs" | "smb" | "folder";
type Category = "movies" | "tvshows" | "musicvideos" | "videos" | "music" | "pictures" | "none";
interface Share {
  id: string; name: string; kind: Kind; host?: string; path: string; user?: string; domain?: string; write?: boolean;
  category: Category; folder_names: boolean; has_password: boolean;
  at: string; mounted: boolean; error: string; detail: string; in_kodi: boolean;
}
interface Info {
  shares: Share[];
  others: { at: string; kind: Kind; source: string }[];
  allowed: boolean;
  busy: boolean;
  missing: string[];
  kodi: { waiting: boolean; error: string; running: boolean; on: boolean };
}
interface Draft {
  id?: string; kind: Kind; name: string; host: string; path: string; user: string; domain: string; password: string;
  write: boolean; category: Category; folder_names: boolean; has_password: boolean;
}

const CATEGORIES: [Category, string, string][] = [
  ["movies", "Films", "Kodi looks up titles and posters"],
  ["tvshows", "TV shows", "One folder per show, as Kodi expects"],
  ["musicvideos", "Music videos", "In the library only with an .nfo file next to each video"],
  ["videos", "Other videos", "Shown as folders, not looked up: concerts, recordings, downloads"],
  ["music", "Music", "Scanned into Kodi's music library"],
  ["pictures", "Pictures", "Shown as folders"],
  ["none", "Not in Kodi", "Only mounted on the box"],
];
const nameOf = (c: Category) => CATEGORIES.find(([k]) => k === c)![1];

// A first guess from the name; always shown, so it can be changed.
export function guess(path: string): Category {
  const n = path.replace(/\/+$/, "").split("/").pop()!.toLowerCase().replace(/[_-]+/g, " ");
  if (/music ?video/.test(n)) return "musicvideos";
  if (/concert|download|record|home ?video/.test(n)) return "videos";
  if (/music|audio|flac|songs|albums/.test(n)) return "music";
  if (/picture|photo|images/.test(n)) return "pictures";
  if (/\btv\b|shows|series|episodes/.test(n)) return "tvshows";
  if (/film|movie|uhd|4k|blu ?ray/.test(n)) return "movies";
  return "videos";
}

const BLANK: Draft = { kind: "nfs", name: "", host: "", path: "", user: "", domain: "", password: "", write: false,
  category: "movies", folder_names: false, has_password: false };
const sentence = (s: string) => s.charAt(0).toUpperCase() + s.slice(1);
const lastPart = (p: string) => p.replace(/\/+$/, "").split("/").pop()!.replace(/_/g, " ");

function kodiState(s: Share, k: Info["kodi"]): string {
  if (s.category === "none") return "";
  if (s.in_kodi) return `${nameOf(s.category)} in Kodi`;
  if (!k.running) return `${nameOf(s.category)}, in Kodi when it next starts`;
  return `${nameOf(s.category)}, waiting for Kodi to restart`;
}

function ShareRow({ s, info, edit, reload }: { s: Share; info: Info; edit: () => void; reload: () => void }) {
  const { toast } = useStore();
  const where = s.kind === "folder" ? s.path : `${s.kind === "nfs" ? "NFS" : "SMB"} ${s.host}${s.kind === "nfs" ? ":" : "/"}${s.path}`;
  const [text, cls] = s.kind === "folder" ? ["Folder on the box", "none"] : s.mounted ? [`Mounted at ${s.at}`, "ok"]
    : info.busy ? ["Mounting", "warn"] : ["Not mounted", "bad"];
  const kodi = kodiState(s, info.kodi);
  const remove = async () => {
    try {
      await del(`shares/item/${s.id}`);
      toast(`${s.name} removed`);
      reload();
    } catch (e) {
      toast(errMsg(e));
    }
  };
  return (
    <div className="input-row">
      <div className="item share">
        <span>
          <b>{s.name}</b>
          <small>{where}{s.write ? ", may be written to" : ""}</small>
          <small><span className={`svc ${cls}`}>{text}</span>{kodi && <> · {kodi}</>}</small>
          {!s.mounted && !info.busy && s.error && <small className="problem" title={s.detail}>{sentence(s.error)}</small>}
        </span>
        <button type="button" className="btn ghost" aria-label={`Edit ${s.name}`} onClick={edit}>Edit</button>
        <ConfirmButton label="Remove" confirm="Click again to remove" onConfirm={remove} />
      </div>
    </div>
  );
}

function Editor({ start, close, reload }: { start: Draft; close: () => void; reload: () => void }) {
  const { toast } = useStore();
  const [d, setD] = useState<Draft>(start);
  const [found, setFound] = useState<{ path: string; note: string }[] | null>(null);
  const [problem, setProblem] = useState("");
  const [busy, setBusy] = useState(false);
  const isNew = !d.id;
  const set = (p: Partial<Draft>) => setD((o) => ({ ...o, ...p }));
  const pick = (path: string) => set({ path, ...(isNew ? { name: lastPart(path), category: guess(path) } : {}) });

  const look = async () => {
    setBusy(true); setProblem(""); setFound(null);
    try {
      const r = await post<{ found: { path: string; note: string }[] }>("shares/browse",
        { kind: d.kind, host: d.host.trim(), user: d.user, domain: d.domain, password: d.password });
      setFound(r.found);
      if (!r.found.length) setProblem("The NAS answers, but shares nothing with this box.");
    } catch (e) {
      setProblem(errMsg(e));
    }
    setBusy(false);
  };
  const save = async () => {
    setBusy(true); setProblem("");
    const { id, has_password, password, ...rest } = d;
    // Left empty: the password that was saved stays.
    const body = { ...rest, name: d.name.trim() || lastPart(d.path), ...(password || !has_password ? { password } : {}) };
    try {
      await post(id ? `shares/item/${id}` : "shares", body);
      toast(d.kind === "folder" ? "Saved" : "Saved: mounting it now");
      reload();
      close();
    } catch (e) {
      setProblem(errMsg(e));
      setBusy(false);
    }
  };
  const input = (key: "name" | "host" | "path" | "user" | "domain", label: string, placeholder: string) => (
    <input type="text" aria-label={label} placeholder={placeholder} value={d[key]} autoCapitalize="none" spellCheck={false}
      onChange={(e) => set({ [key]: e.target.value })} />
  );
  return (
    <div className="editor">
      {d.kind !== "folder" && (
        <>
          <Row name="Type" help="NFS is usually faster for 4K films; SMB is what Windows and most NAS boxes offer">
            <Seg label="Type of share" value={d.kind} onChange={(kind) => { set({ kind }); setFound(null); setProblem(""); }}
              options={[["nfs", "NFS"], ["smb", "SMB (Samba)"]]} />
          </Row>
          <Row name="NAS address">{input("host", "NAS address", "192.168.1.20")}</Row>
          {d.kind === "smb" && (
            <>
              <Row name="User name" help="Empty for a share open to guests">{input("user", "User name", "")}</Row>
              <Row name="Password" help={d.has_password ? "Empty: the saved one stays" : undefined}>
                <input type="password" aria-label="Password of the share" autoComplete="new-password" value={d.password}
                  onChange={(e) => set({ password: e.target.value })} />
              </Row>
            </>
          )}
          <div className="buttons">
            <button type="button" className="btn ghost" disabled={busy || !d.host.trim()} onClick={look}>
              {busy ? "Please wait" : "Find its shares"}
            </button>
          </div>
          {found && found.length > 0 && (
            <div className="picks" role="group" aria-label="Shares found">
              {found.map((f) => (
                <button key={f.path} type="button" className="pick" title={f.note} aria-pressed={f.path === d.path}
                  onClick={() => pick(f.path)}>{f.path}</button>
              ))}
            </div>
          )}
          <Row name={d.kind === "nfs" ? "Export" : "Share"} help={d.kind === "nfs" ? "The full path on the NAS" : "A folder in it may follow: media/films"}>
            {input("path", "Share", d.kind === "nfs" ? "/mnt/pool/films" : "films")}
          </Row>
        </>
      )}
      {d.kind === "folder" && <Row name="Folder" help="Already on the box; Kestrel does not mount it">{input("path", "Folder", "/mnt/nas/films")}</Row>}
      <Row name="Name" help="What Kodi calls it">{input("name", "Name", lastPart(d.path) || "Films")}</Row>
      <Row name="Category in Kodi" help={CATEGORIES.find(([k]) => k === d.category)![2]}>
        <select aria-label="Category in Kodi" value={d.category} onChange={(e) => set({ category: e.target.value as Category })}>
          {CATEGORIES.map(([k, n]) => <option key={k} value={k}>{n}</option>)}
        </select>
      </Row>
      {d.category === "movies" && (
        <Row name="Each film has its own folder" help="Kodi then goes by the folder's name instead of the file's">
          <Switch checked={d.folder_names} label="Each film has its own folder" onChange={(folder_names) => set({ folder_names })} />
        </Row>
      )}
      {d.kind !== "folder" && (
        <Row name="Allow changes" help="Off: nothing on the box can change or delete files on the NAS">
          <Switch checked={d.write} label="Allow changes" onChange={(write) => set({ write })} />
        </Row>
      )}
      {problem && <p className="note problem" role="alert">{sentence(problem)}</p>}
      <div className="buttons">
        <button type="button" className="btn" disabled={busy || !d.path.trim() || (d.kind !== "folder" && !d.host.trim())} onClick={save}>
          {isNew ? "Add" : "Save"}
        </button>
        <button type="button" className="btn ghost" onClick={close}>Cancel</button>
      </div>
    </div>
  );
}

export function Shares() {
  const { toast } = useStore();
  const [info, reload] = usePoll<Info>("shares", 3000);
  const [draft, setDraft] = useState<Draft | null>(null);
  if (!info) return null;
  const { kodi } = info;
  const inKodi = info.shares.some((s) => s.category !== "none");
  const call = async (path: string, ok: string) => {
    try {
      await post(path);
      toast(ok);
      window.setTimeout(reload, 800);
    } catch (e) {
      toast(errMsg(e));
    }
  };
  const editor = draft && <Editor key={draft.id || "new"} start={draft} close={() => setDraft(null)} reload={reload} />;
  const broken = info.shares.some((s) => !s.mounted);
  return (
    <>
      {(!info.allowed || info.missing.length > 0) && (
        <Group title="Not set up yet">
          {!info.allowed && <Note>The box doesn't let the web UI mount shares yet. Update with <code>scripts/update.sh</code>, or install the kestrel package again.</Note>}
          {info.missing.length > 0 && <Note>Missing on the box: <code>sudo apt install {info.missing.join(" ")}</code></Note>}
        </Group>
      )}
      <Group title="Shares">
        {info.shares.length === 0 && !draft && <Note>None yet. Add a folder from your NAS and choose what is in it; Kodi gets it by itself.</Note>}
        <div className="list">
          {info.shares.map((s) => draft?.id === s.id ? <div key={s.id}>{editor}</div> : (
            <ShareRow key={s.id} s={s} info={info} reload={reload}
              edit={() => setDraft({ ...BLANK, ...s, password: "" })} />
          ))}
        </div>
        {draft && !draft.id && editor}
        {!draft && (
          <div className="buttons">
            <button type="button" className="btn" onClick={() => setDraft({ ...BLANK, host: info.shares.find((s) => s.host)?.host || "" })}>Add a share</button>
            {broken && !info.busy && <button type="button" className="btn ghost" onClick={() => call("shares/retry", "Trying again")}>Try again</button>}
          </div>
        )}
      </Group>
      {info.others.length > 0 && (
        <Group title="Already mounted on the box">
          <Note>Set up outside this page, for example in /etc/fstab. They can go to Kodi as they are.</Note>
          <div className="list">
            {info.others.map((o) => (
              <div className="item" key={o.at}>
                <span><b>{o.at}</b><small>{o.source}</small></span>
                <button type="button" className="btn ghost" aria-label={`Add ${o.at} to Kodi`}
                  onClick={() => setDraft({ ...BLANK, kind: "folder", path: o.at, name: lastPart(o.at), category: guess(o.at) })}>Add to Kodi</button>
              </div>
            ))}
          </div>
        </Group>
      )}
      {(inKodi || kodi.waiting) && (
        <Group title="Kodi">
          <Row name={!kodi.waiting ? "Kodi has them all" : kodi.running ? "Kodi has to restart" : "Kodi is not running"}
            help={!kodi.waiting ? "New films appear after Kodi's own library update"
              : kodi.running ? "It does so by itself shortly, or after the film that is playing" : "It gets them when it starts"}>
            {kodi.waiting && kodi.running && (
              <ConfirmButton label="Restart Kodi now" confirm="Click again: a film from Kodi stops"
                onConfirm={() => call("system/restart/kestrel-kodi", "Restarting Kodi")} />
            )}
          </Row>
          {kodi.error && <Note>{kodi.error}</Note>}
          <Note>
            This is the Kodi that runs inside Kestrel. Removing a share takes its source out of Kodi; films already in
            the library go with Kodi&rsquo;s own &ldquo;Clean library&rdquo;.
          </Note>
        </Group>
      )}
    </>
  );
}
