# SPDX-License-Identifier: GPL-3.0-or-later
"""Mount the shares in /var/lib/kestrel/shares.json (kestrel-shares.service, root).

Each share becomes a systemd mount and automount unit in /run, so nothing is
left behind in /etc and a NAS that is off when the box starts is mounted when
a film on it is first opened. Runs at every start of kestreld and whenever the
web UI changes the list; what has not changed is left alone.

The list belongs to the kestrel user, this runs as root: every value is checked
again (shares.clean), only the folder /mnt/kestrel is used, and shares are
mounted without programs, devices or set-user-id files.

    python3 -m kestrel_ui.mount_shares            # mount and unmount as the list says
    python3 -m kestrel_ui.mount_shares --clear    # unmount all of them (uninstall)
"""

import argparse
import json
import os
import pwd
import stat
import subprocess
import sys

from . import shares as sh

CONFIG = "/var/lib/kestrel/shares.json"
UNITS = "/run/systemd/system"
RUN = os.path.dirname(sh.STATUS)
PREFIX = sh.MOUNT_ROOT.strip("/").replace("/", "-") + "-"  # unit names: mnt-kestrel-<id>.mount
COMMON = "nosuid,nodev,noexec,_netdev"


def read_config(path):
    """The list, read without following a link the kestrel user could have put there."""
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    except FileNotFoundError:
        return {}
    with os.fdopen(fd) as f:
        st = os.fstat(f.fileno())
        if not stat.S_ISREG(st.st_mode) or st.st_size > 1 << 20:
            raise ValueError(f"{path} is not a list of shares")
        return json.load(f)


def units(s, uid, gid):
    """{file name: text} of a share's two units."""
    where, mode = sh.local_path(s), "rw" if s["write"] else "ro"
    if s["kind"] == "nfs":
        what, kind = f"{s['host']}:{s['path']}", "nfs"
        # soft: a NAS that goes away gives an error, not a film that hangs for ever.
        opts = f"{mode},soft,timeo=50,retrans=2,retry=0,{COMMON}"
    else:
        what, kind = f"//{s['host']}/{s['path']}", "cifs"
        who = f"credentials={RUN}/{s['id']}.cred" + ("" if s["user"] else ",guest")
        opts = (f"{mode},{who},uid={uid},gid={gid},forceuid,forcegid,file_mode=0664,dir_mode=0775,"
                f"iocharset=utf8,soft,{COMMON}")
    def esc(v):
        return v.replace("%", "%%")
    head = ("# Made by kestrel-shares.service from Kestrel's web UI (Network shares).\n[Unit]\n"
            f"Description=Kestrel share {s['id']}\n"
            # Kodi asks often while a NAS is off; never give up for good.
            "StartLimitIntervalSec=0\n")
    base = PREFIX + s["id"]
    return {
        base + ".mount": head + "After=network-online.target\nWants=network-online.target\n\n[Mount]\n"
                         f"What={esc(what)}\nWhere={where}\nType={kind}\nOptions={esc(opts)}\nTimeoutSec=20\n",
        base + ".automount": head + f"\n[Automount]\nWhere={where}\n",
    }


def _read(path):
    try:
        with open(path) as f:
            return f.read()
    except OSError:
        return None


class Mounter:
    def __init__(self, config=CONFIG, unit_dir=UNITS, run_dir=RUN, run=None, owner=None):
        self.config, self.unit_dir, self.run_dir = config, unit_dir, run_dir
        self.run = run or self._run
        self.owner = owner or (lambda: pwd.getpwnam("kestrel"))

    @staticmethod
    def _run(*args, timeout=90):
        try:
            p = subprocess.run(args, capture_output=True, text=True, timeout=timeout, errors="replace")
            return p.returncode, (p.stdout + p.stderr).strip()
        except (OSError, subprocess.TimeoutExpired) as e:
            return 1, str(e)

    def status(self, **kw):
        tmp = os.path.join(self.run_dir, "status.json.tmp")
        with open(tmp, "w") as f:
            json.dump(kw, f)
        os.chmod(tmp, 0o644)
        os.replace(tmp, os.path.join(self.run_dir, "status.json"))

    def present(self):
        """Ids that have units now."""
        return {n[len(PREFIX):].rsplit(".", 1)[0] for n in os.listdir(self.unit_dir)
                if n.startswith(PREFIX) and n.endswith((".mount", ".automount"))}

    def remove(self, sid):
        base, where = PREFIX + sid, f"{sh.MOUNT_ROOT}/{sid}"
        code, _ = self.run("systemctl", "stop", base + ".automount", base + ".mount")
        if code != 0 or self.run("systemctl", "is-active", "--quiet", base + ".mount")[0] == 0:
            # A film on it is open, or the NAS is gone: let go of it anyway.
            self.run("umount", "-l", where)
        for f in (base + ".automount", base + ".mount"):
            if os.path.lexists(os.path.join(self.unit_dir, f)):
                os.unlink(os.path.join(self.unit_dir, f))
        cred = os.path.join(self.run_dir, sid + ".cred")
        if os.path.lexists(cred):
            os.unlink(cred)

    def why(self, unit):
        """What mount said when it failed (systemctl only says to look in the journal)."""
        _, out = self.run("journalctl", "-b", "-u", unit, "-n", "20", "-o", "cat", "--no-pager")
        said = [x for x in out.splitlines() if x.startswith("mount") or "mount error" in x]
        said = [x for x in said if not x.lower().startswith("refer to")]
        return said[-1] if said else "timed out" if "timed out" in out.lower() else "could not be mounted"

    def apply(self, clear=False):
        os.makedirs(self.unit_dir, exist_ok=True)
        os.makedirs(self.run_dir, mode=0o755, exist_ok=True)
        errors = {}
        listed, bad = ([], []) if clear else sh.clean_all(read_config(self.config))
        for e in bad:
            print(f"left out: {e}", flush=True)
        listed = [s for s in listed if s["kind"] != "folder"]
        if not listed and not self.present():
            self.status(busy=False, errors={})
            return errors
        self.status(busy=True, errors={})
        try:
            me = self.owner() if listed else None
            files = {s["id"]: units(s, me.pw_uid, me.pw_gid) for s in listed}
            creds = {s["id"]: sh.credentials(s) for s in listed if s["kind"] == "smb"}
            gone = []
            for sid in self.present():
                same = sid in files and all(_read(os.path.join(self.unit_dir, n)) == t for n, t in files[sid].items()) \
                    and _read(os.path.join(self.run_dir, sid + ".cred")) == creds.get(sid)
                if not same:
                    print(f"unmounting {sid}", flush=True)
                    self.remove(sid)
                    if sid not in files:
                        gone.append(sid)
            for sid, text in creds.items():
                p = os.path.join(self.run_dir, sid + ".cred")
                if _read(p) != text:
                    fd = os.open(p, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
                    with os.fdopen(fd, "w") as f:
                        f.write(text)
            for us in files.values():
                for n, t in us.items():
                    p = os.path.join(self.unit_dir, n)
                    if _read(p) != t:
                        with open(p, "w") as f:
                            f.write(t)
            self.run("systemctl", "daemon-reload")
            for sid in gone:
                try:
                    os.rmdir(f"{sh.MOUNT_ROOT}/{sid}")
                except OSError:
                    pass
            if files:
                ids = list(files)
                self.run("systemctl", "start", *[PREFIX + i + ".automount" for i in ids])
                # Now as well, not only when first used: the web UI can then say what is wrong.
                self.run("systemctl", "start", *[PREFIX + i + ".mount" for i in ids])
                for i in ids:
                    if self.run("systemctl", "is-active", "--quiet", PREFIX + i + ".mount")[0] != 0:
                        errors[i] = self.why(PREFIX + i + ".mount")
                        print(f"{i}: {errors[i]}", flush=True)
                    else:
                        print(f"{i}: mounted on {sh.MOUNT_ROOT}/{i}", flush=True)
        finally:
            self.status(busy=False, errors=errors)
        return errors


def main():
    ap = argparse.ArgumentParser(prog="kestrel-shares", description=__doc__.split("\n")[0])
    ap.add_argument("--clear", action="store_true", help="unmount all shares Kestrel has mounted")
    a = ap.parse_args()
    if os.geteuid() != 0:
        sys.exit("run as root (systemctl restart kestrel-shares)")
    try:
        Mounter().apply(clear=a.clear)
    except (OSError, ValueError, KeyError) as e:
        sys.exit(f"kestrel-shares: {e}")


if __name__ == "__main__":
    main()
