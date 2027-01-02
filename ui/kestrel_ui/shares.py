# SPDX-License-Identifier: GPL-3.0-or-later
"""Network shares (Set-up > Network shares): NFS exports and SMB/Samba shares
mounted on the box, and added to Kodi with a category.

Three programs work together, each with only the rights it needs:

  this module       in kestrel-ui, as the kestrel user: keeps the list in
                    /var/lib/kestrel/shares.json (readable by kestrel only, it
                    holds the SMB passwords) and asks systemd to run the next one
  mount_shares.py   kestrel-shares.service, as root: reads the list, checks it
                    again, and makes systemd mount units of it
  kodi_sources.py   before Kodi starts (kestrel-kodi.service): writes Kodi's
                    sources and their categories, because Kodi overwrites them
                    while it runs

The checks here are used by all three: root trusts nothing in the file.
"""

import json
import os
import re
import shutil
import socket
import subprocess
import tempfile
import threading
import time

from . import logs

log = logs.get("shares")

MOUNT_ROOT = "/mnt/kestrel"          # every share is a folder in here
STATUS = "/run/kestrel-shares/status.json"  # written by mount_shares.py
SERVICE = "kestrel-shares.service"
MAX_SHARES = 64

# category -> (section of Kodi's sources.xml, content type, scraper). The
# scrapers all come with Kodi; music and pictures have no content type.
CATEGORIES = {
    "movies": ("video", "movies", "metadata.themoviedb.org.python"),
    "tvshows": ("video", "tvshows", "metadata.tvshows.themoviedb.org.python"),
    "musicvideos": ("video", "musicvideos", "metadata.local"),
    "videos": ("video", "", ""),
    "music": ("music", "", ""),
    "pictures": ("pictures", "", ""),
    "none": ("", "", ""),
}
SCANNED = ("movies", "tvshows", "musicvideos", "music")  # have a library to fill

_ID = re.compile(r"^[a-z0-9][a-z0-9_]{0,39}$")
_HOST = re.compile(r"^[A-Za-z0-9]([A-Za-z0-9.-]{0,251}[A-Za-z0-9])?$")
_BAD = re.compile(r"[\x00-\x1f\x7f\\]")  # would end a line or escape in a unit file


def _text(d, key, limit=255, what=None):
    v = d.get(key, "")
    if not isinstance(v, str) or len(v) > limit or re.search(r"[\x00-\x1f\x7f]", v):
        raise ValueError(f"{what or key} is not valid")
    return v


def clean(d):
    """One share as it is kept and mounted, or ValueError saying what is wrong."""
    if not isinstance(d, dict):
        raise ValueError("a share must be an object")
    kind = d.get("kind")
    if kind not in ("nfs", "smb", "folder"):
        raise ValueError("the type must be NFS, SMB or a folder")
    sid = d.get("id")
    if not isinstance(sid, str) or not _ID.match(sid):
        raise ValueError("the share's id is not valid")
    name = _text(d, "name", 60, "the name").strip()
    if not name:
        raise ValueError("give the share a name")
    category = d.get("category", "none")
    if category not in CATEGORIES:
        raise ValueError("unknown category")
    out = {"id": sid, "name": name, "kind": kind, "category": category,
           "folder_names": d.get("folder_names") is True}
    path = _text(d, "path", 1024, "the path").strip()
    if _BAD.search(path) or ".." in path.split("/"):
        raise ValueError("the path cannot hold a backslash or '..' (write NAS folders with /)")
    if kind == "folder":
        if not path.startswith("/") or not path.strip("/"):
            raise ValueError("give the folder's full path, e.g. /mnt/nas/films")
        out["path"] = os.path.normpath("/" + path.lstrip("/"))
        return out
    host = _text(d, "host", 253, "the NAS address").strip()
    if not _HOST.match(host):
        raise ValueError("give the NAS's address or name, e.g. 192.168.1.20")
    out["host"] = host
    out["write"] = d.get("write") is True
    if kind == "nfs":
        path = "/" + path.strip("/")
        if path == "/":
            raise ValueError("give the export's path, e.g. /mnt/pool/films")
        out["path"] = path
        return out
    path = path.strip("/")
    if not path:
        raise ValueError("give the share's name, e.g. films or media/films")
    out["path"] = path
    user, domain = _text(d, "user", 104, "the user name").strip(), _text(d, "domain", 64, "the domain").strip()
    if "\\" in user and not domain:  # DOMAIN\user, as Windows writes it
        domain, user = user.split("\\", 1)
    if "\\" in user or "\\" in domain:
        raise ValueError("the user name is not valid")
    out["user"], out["domain"] = user, domain
    out["password"] = _text(d, "password", 127, "the password") if user else ""
    return out


def clean_all(data):
    """(shares, [errors]) of the whole file. Bad or repeated entries are left out."""
    rows = data.get("shares") if isinstance(data, dict) else None
    out, errors, seen = [], [], set()
    for d in (rows if isinstance(rows, list) else [])[:MAX_SHARES]:
        try:
            s = clean(d)
        except ValueError as e:
            errors.append(str(e))
            continue
        if s["id"] in seen:
            errors.append(f"{s['id']} is there twice")
            continue
        seen.add(s["id"])
        out.append(s)
    return out, errors


def local_path(s):
    """Where the share's files are on the box."""
    return s["path"] if s["kind"] == "folder" else f"{MOUNT_ROOT}/{s['id']}"


def wanted_sources(shares):
    """What Kodi should have: {path with / at the end: {name, category, folder_names}}."""
    return {local_path(s).rstrip("/") + "/": {"name": s["name"], "category": s["category"],
                                              "folder_names": s["folder_names"] and s["category"] == "movies"}
            for s in shares if s["category"] != "none"}


def write_json(path, data):
    """Replace a file at once, readable by this user only."""
    tmp = path + ".tmp"
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd, "w") as f:
        os.fchmod(f.fileno(), 0o600)
        json.dump(data, f, indent=1)
    os.replace(tmp, path)


def read_json(path):
    try:
        with open(path) as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError):
        return {}


def new_id(name, taken):
    base = re.sub(r"[^a-z0-9]+", "_", name.lower()).strip("_")[:32] or "share"
    sid, n = base, 2
    while sid in taken:
        sid, n = f"{base}_{n}", n + 1
    return sid


def parse_mounts(text):
    """Network mounts in /proc/self/mountinfo: {mount point: (type, source, writable)}."""
    def plain(s):  # \040 is a space
        return re.sub(r"\\([0-7]{3})", lambda m: chr(int(m.group(1), 8)), s)
    out = {}
    for line in text.splitlines():
        left, _, right = line.partition(" - ")
        a, b = left.split(" "), right.split(" ")
        if len(a) < 6 or len(b) < 2:
            continue
        if b[0] in ("nfs", "nfs4", "cifs", "smb3"):
            opts = (b[2] if len(b) > 2 else "").split(",") + a[5].split(",")
            out[plain(a[4])] = ("nfs" if b[0].startswith("nfs") else "smb", plain(b[1]), "ro" not in opts)
    return out


def explain(raw, kind):
    """mount's own words -> what to do about them."""
    e = raw.lower()
    if not e:
        return ""
    if "helper program" in e or "unknown filesystem" in e:
        return "the box lacks the program for it: sudo apt install " + ("nfs-common" if kind == "nfs" else "cifs-utils")
    if "error(13)" in e or "permission denied" in e or "access denied" in e or "operation not permitted" in e:
        return ("the NAS refuses this box: allow its address in the NFS export's settings" if kind == "nfs"
                else "wrong user name or password, or this user may not open the share")
    if "error(2)" in e or "error(6)" in e or "no such file" in e or "no such device or address" in e:
        return "the NAS has no such " + ("export: check the path" if kind == "nfs" else "share: check the name")
    if "resolve" in e or "name or service not known" in e or "could not resolve" in e:
        return "the NAS's name is not known on the network: use its address"
    if any(x in e for x in ("timed out", "timeout", "no route", "unreachable", "refused", "host is down",
                            "error(112)", "error(113)", "error(111)", "error(115)", "error(101)")):
        return "the NAS does not answer: is it on, at this address, with " + ("NFS" if kind == "nfs" else "SMB") + " switched on?"
    return raw[:300]


def _run(args, timeout=15):
    p = subprocess.run(args, capture_output=True, text=True, timeout=timeout, errors="replace",
                       stdin=subprocess.DEVNULL, env=dict(os.environ, LC_ALL="C.UTF-8"))
    return p.returncode, p.stdout, p.stderr


def have(tool):
    return shutil.which(tool, path=os.environ.get("PATH", "") + ":/usr/sbin:/sbin:/usr/bin") or ""


class Shares:
    """The list, its state, and looking for shares on a NAS. Used by server.Api."""

    def __init__(self, state_dir, system=None, run=_run, status=STATUS, mountinfo="/proc/self/mountinfo"):
        self.path = os.path.join(state_dir, "shares.json")
        self.kodi_state = os.path.join(state_dir, "kodi-sources.json")
        self.system, self.run = system, run
        self.status_path, self.mountinfo = status, mountinfo
        self.lock = threading.Lock()

    # ---- the list ----------------------------------------------------------------
    def load(self):
        return clean_all(read_json(self.path))[0]

    def _save(self, shares):
        write_json(self.path, {"shares": shares})

    def mounts(self):
        try:
            with open(self.mountinfo) as f:
                return parse_mounts(f.read())
        except OSError:
            return {}

    def info(self):
        shares, mounts = self.load(), self.mounts()
        st = read_json(self.status_path)
        errors = st.get("errors") if isinstance(st.get("errors"), dict) else {}
        kodi = read_json(self.kodi_state)
        applied = kodi.get("applied") if isinstance(kodi.get("applied"), dict) else {}
        want = wanted_sources(shares)
        rows = []
        for s in shares:
            at = local_path(s)
            on = at in mounts or s["kind"] == "folder"
            raw = "" if on else str(errors.get(s["id"], ""))
            key = at.rstrip("/") + "/"
            rows.append({**{k: v for k, v in s.items() if k != "password"},
                         "has_password": bool(s.get("password")), "at": at, "mounted": on,
                         "error": explain(raw, s["kind"]), "detail": raw,
                         "in_kodi": key in want and _same(applied.get(key), want[key])})
        ours = {r["at"] for r in rows}
        sysinfo = self.system.status() if self.system else {"allowed": False, "services": []}
        svc = next((x for x in sysinfo["services"] if x["unit"] == "kestrel-kodi"), {})
        return {"shares": rows,
                # Mounted some other way (fstab): can be added to Kodi as they are.
                "others": [{"at": at, "kind": k, "source": src} for at, (k, src, _) in sorted(mounts.items())
                           if at not in ours],
                "allowed": bool(sysinfo["allowed"]),
                "busy": bool(st.get("busy")),
                "missing": [p for tool, p in (("mount.nfs", "nfs-common"), ("mount.cifs", "cifs-utils"),
                                              ("smbclient", "smbclient")) if not have(tool)],
                "kodi": {"waiting": not self.kodi_done(shares), "error": str(kodi.get("error", "")),
                         "running": svc.get("active") == "active", "on": bool(svc.get("enabled"))}}

    def kodi_done(self, shares=None):
        """Kodi has everything as asked (also: what was taken away is gone)."""
        want = wanted_sources(self.load() if shares is None else shares)
        a = read_json(self.kodi_state).get("applied")
        a = a if isinstance(a, dict) else {}
        return set(a) == set(want) and all(_same(a[p], want[p]) for p in want)

    def put(self, body, sid=None):
        """Add a share (sid None) or change one; then mount."""
        if not isinstance(body, dict):
            raise ValueError("expected a JSON object")
        with self.lock:
            shares = self.load()
            old = next((s for s in shares if s["id"] == sid), None)
            if sid is not None and old is None:
                raise ValueError("no such share")
            d = dict(body)
            d["id"] = sid or new_id(str(d.get("name", "")), {s["id"] for s in shares} | self._folders())
            if old and "password" not in body and old["kind"] == d.get("kind") == "smb" and old["password"]:
                # Kept only for the same user on the same NAS, or anyone who can
                # open this page could have it sent to another machine.
                new = clean({**d, "password": ""})
                if (new["host"], new["user"], new["domain"]) == (old["host"], old["user"], old["domain"]):
                    d["password"] = old["password"]
                elif new["user"]:
                    raise ValueError("type the password again: the NAS or the user has changed")
            s = clean(d)
            if any(x["id"] != s["id"] and _place(x) == _place(s) for x in shares):
                raise ValueError("that one is in the list already")
            if old is None and len(shares) >= MAX_SHARES:
                raise ValueError(f"no more than {MAX_SHARES} shares")
            self._save([s if x["id"] == sid else x for x in shares] + ([] if old else [s]))
        log.info("share %s %s (%s)", s["id"], "changed" if old else "added", s["kind"])
        self.apply()
        return s["id"]

    def delete(self, sid):
        with self.lock:
            shares = self.load()
            if not any(s["id"] == sid for s in shares):
                raise ValueError("no such share")
            self._save([s for s in shares if s["id"] != sid])
        log.info("share %s removed", sid)
        self.apply()

    @staticmethod
    def _folders():
        """Folders in use under MOUNT_ROOT (also ones put there by hand)."""
        try:
            return set(os.listdir(MOUNT_ROOT))
        except OSError:
            return set()

    def apply(self):
        """Have root mount and unmount as the list says (also: try again)."""
        if self.system:
            self.system._systemctl("restart", "--no-block", SERVICE)

    # ---- looking for shares --------------------------------------------------------
    def browse(self, body):
        """What a NAS offers: [{"path", "note"}]."""
        b = body if isinstance(body, dict) else {}
        kind = b.get("kind")
        probe = clean({"id": "x", "name": "x", "path": "x", **{k: b.get(k, "") for k in ("host", "user", "domain", "password")},
                       "kind": kind if kind in ("nfs", "smb") else ""})
        tool = "showmount" if kind == "nfs" else "smbclient"
        if not have(tool):
            raise ValueError(f"the box lacks {tool}: sudo apt install " + ("nfs-common" if kind == "nfs" else "smbclient"))
        try:
            return {"found": self._nfs(probe) if kind == "nfs" else self._smb(probe)}
        except subprocess.TimeoutExpired:
            raise ValueError(explain("timed out", kind))

    def _nfs(self, s):
        code, out, err = self.run([have("showmount"), "--no-headers", "-e", s["host"]])
        if code != 0:
            e = explain(err.strip(), "nfs")
            raise ValueError(e + " (a NAS with NFS 4 only cannot list its exports: type the path)")
        found = []
        for line in out.splitlines():
            m = re.match(r"^(/.*?)\s+(\S+)$", line.strip()) or re.match(r"^(/.*)$", line.strip())
            if m:
                found.append({"path": m.group(1), "note": m.group(2) if m.lastindex == 2 else ""})
        return sorted(found, key=lambda x: x["path"].lower())

    def _smb(self, s):
        # The password goes in a file only we can read: a command line is public.
        with tempfile.NamedTemporaryFile("w", prefix="kestrel-smb-") as f:
            f.write(credentials(s))
            f.flush()
            code, out, err = self.run([have("smbclient"), "-g", "-L", "//" + s["host"], "-A", f.name, "-t", "10"]
                                      + ([] if s["user"] else ["-N"]))
        found = []
        for line in out.splitlines():
            p = line.split("|")
            if len(p) >= 2 and p[0] == "Disk" and not p[1].endswith("$"):
                found.append({"path": p[1], "note": p[2] if len(p) > 2 else ""})
        if code != 0 and not found:
            raw = (err.strip() or out.strip()).replace("\n", " ")
            low = raw.upper()
            if "LOGON_FAILURE" in low or "ACCESS_DENIED" in low:
                raise ValueError("the NAS wants a user name and password" if not s["user"] else explain("error(13)", "smb"))
            if "NT_STATUS_NOT_FOUND" in low:
                raise ValueError(explain("could not resolve", "smb"))
            if any(x in low for x in ("UNREACHABLE", "REFUSED", "TIMEOUT", "HOST_DOWN", "UNSUCCESSFUL")):
                raise ValueError(explain("timed out", "smb"))
            raise ValueError(raw[:300] or "the NAS did not answer")
        return sorted(found, key=lambda x: x["path"].lower())


def credentials(s):
    """The file mount.cifs and smbclient read the SMB user from."""
    out = f"username={s['user'] or 'guest'}\npassword={s.get('password', '')}\n"
    return out + (f"domain={s['domain']}\n" if s.get("domain") else "")


def _place(s):
    return (s["kind"], s.get("host", "").lower(), s["path"])


def _same(a, b):
    return isinstance(a, dict) and all(a.get(k) == b[k] for k in b)


# ---- Kodi ----------------------------------------------------------------------------
class Kodi:
    """Gets the list into Kodi without anyone having to think of it: restarts
    Kodi (its start writes the sources) when no film plays, then has it scan the
    new folders into its library, one after the other."""

    SETTLE = 10   # seconds after the last change, so several shares need one restart
    AGAIN = 60    # between two tries for the same list

    def __init__(self, shares, system, playback, rpc=None, clock=time.monotonic):
        self.shares, self.system = shares, system
        self.playback = playback      # () -> the engine's playback status
        self.rpc = rpc or kodi_rpc
        self.clock = clock
        self.seen, self.since, self.tries, self.last = None, 0.0, 0, -1e9
        self.started = -1e9

    def _running(self):
        k = next((s for s in self.system.status()["services"] if s["unit"] == "kestrel-kodi"), {})
        return k.get("active") == "active"

    def tick(self):
        shares = self.shares.load()
        want = json.dumps(wanted_sources(shares), sort_keys=True)
        now = self.clock()
        if want != self.seen:
            self.seen, self.since, self.tries = want, now, 0
        done = self.shares.kodi_done(shares)
        scan = read_json(self.shares.kodi_state).get("scan")
        if done and not scan:
            return ""
        if not self._running():
            return ""   # its next start writes the sources
        if not done:
            # Twice: a Kodi that never ran has no library to set a category in.
            if now - self.since < self.SETTLE or now - self.last < self.AGAIN or self.tries >= 2:
                return ""
            pb = self.playback()
            if pb.get("path") and pb.get("state") in ("playing", "paused"):
                return ""   # the film was started by Kodi and would stop with it
            self.tries += 1
            self.last = now
            log.info("restarting Kodi: its sources have changed")
            self.system.restart("kestrel-kodi")
            return "restart"
        return self._scan(scan, {local_path(s).rstrip("/") + "/": s for s in shares})

    def _scan(self, todo, shares):
        path = next((p for p in todo if p in shares), None)
        if path is not None:
            s = shares[path]
            if s["kind"] != "folder" and local_path(s) not in self.shares.mounts():
                # Not now: an empty folder would be scanned. Others first.
                path = next((p for p in todo if p in shares and (shares[p]["kind"] == "folder" or
                             local_path(shares[p]) in self.shares.mounts())), "")
                if not path:
                    return ""
            # Kodi stops a scan that runs when it is asked for another.
            r = self.rpc("XBMC.GetInfoBooleans", {"booleans": ["Library.IsScanning"]})
            if r is None or r.get("Library.IsScanning"):
                return ""
            what = "AudioLibrary" if shares[path]["category"] == "music" else "VideoLibrary"
            if self.rpc(what + ".Scan", {"directory": path}) is None:
                return ""
            log.info("Kodi scans %s into its library", path)
        st = read_json(self.shares.kodi_state)
        st["scan"] = [p for p in st.get("scan", []) if p != path and p in shares]
        write_json(self.shares.kodi_state, st)
        return "scan" if path else ""

    def watch(self, every_s=5):
        while True:
            try:
                self.tick()
            except Exception as e:  # the engine or systemd restarting: next time
                log.debug("Kodi's sources: %s", e)
            time.sleep(every_s)


def kodi_rpc(method, params, addr=("127.0.0.1", 9090), timeout=5):
    """One JSON-RPC call to Kodi on this box. None when it doesn't answer (still
    starting, or "Allow remote control from applications on this system" is off)."""
    try:
        with socket.create_connection(addr, timeout=timeout) as c:
            c.sendall(json.dumps({"jsonrpc": "2.0", "id": "kestrel", "method": method, "params": params}).encode())
            buf, dec = "", json.JSONDecoder()
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                data = c.recv(65536)
                if not data:
                    return None
                buf += data.decode("utf-8", "replace")
                while buf.strip():  # notifications come on the same connection
                    try:
                        msg, n = dec.raw_decode(buf.lstrip())
                    except ValueError:
                        break
                    buf = buf.lstrip()[n:]
                    if isinstance(msg, dict) and msg.get("id") == "kestrel":
                        r = msg.get("result")
                        return r if isinstance(r, dict) else ({"ok": r} if r is not None else None)
    except OSError:
        pass
    return None
