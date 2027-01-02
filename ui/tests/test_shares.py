# SPDX-License-Identifier: GPL-3.0-or-later
import json
import os
import sqlite3
import stat
import tempfile
import types
import unittest
import xml.etree.ElementTree as ET

from kestrel_ui import kodi_sources as ks
from kestrel_ui import shares as sh
from kestrel_ui.mount_shares import Mounter, read_config, units
from kestrel_ui.profiles import Profiles
from kestrel_ui.server import Api

NFS = {"kind": "nfs", "name": "4K UHD", "host": "10.1.30.54", "path": "/mnt/NAS3/4KUHD", "category": "movies"}
SMB = {"kind": "smb", "name": "TV", "host": "nas.local", "path": "media/TV shows", "user": "WORK\\bob",
       "password": "s3cret,x", "category": "tvshows"}
MOUNTINFO = (
    "30 1 0:25 / /mnt/kestrel/4k_uhd rw,relatime shared:1 - autofs systemd-1 rw,fd=50\n"
    "31 30 0:44 / /mnt/kestrel/4k_uhd ro,nosuid,relatime shared:2 - nfs4 10.1.30.54:/mnt/NAS3/4KUHD rw,vers=4.2\n"
    "32 1 0:45 / /mnt/nas3/Hindi\\040Music rw,relatime shared:3 - nfs4 10.1.30.54:/mnt/NAS3/Hindi\\040Music rw\n"
    "33 1 8:1 / / rw - ext4 /dev/sda1 rw\n")


class FakeSystem:
    def __init__(self, kodi="active"):
        self.calls, self.kodi = [], kodi

    def status(self):
        return {"allowed": True, "services": [{"unit": "kestrel-kodi", "active": self.kodi, "enabled": True}]}

    def _systemctl(self, *a):
        self.calls.append(a)

    def restart(self, unit):
        self.calls.append(("restart", unit))


class Base(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.dir = t.name
        self.system = FakeSystem()
        mi = os.path.join(self.dir, "mountinfo")
        with open(mi, "w") as f:
            f.write(MOUNTINFO)
        self.sh = sh.Shares(self.dir, self.system, status=os.path.join(self.dir, "status.json"), mountinfo=mi)


class Checks(unittest.TestCase):
    def bad(self, **kw):
        with self.assertRaises(ValueError, msg=str(kw)):
            sh.clean(dict(NFS, id="x", **kw) if kw.get("kind") != "smb" else dict(SMB, id="x", **kw))

    def test_refuses_what_could_reach_root(self):
        for host in ("", "-o", "a b", "nas;id", "nas\nWhat=x", "nas:/x", "nas,exec"):
            self.bad(host=host)
        for path in ("", "/", "/a\nOptions=suid", "/a/../../etc", "/a\\", "/a\x00"):
            self.bad(path=path)
        for sid in ("", "../x", "a-b", "A", "a/b", "a" * 50, None, 3):
            with self.assertRaises(ValueError):
                sh.clean(dict(NFS, id=sid))
        self.bad(kind="smb", password="a\nusername=root")
        self.bad(kind="smb", user="a\nb")
        self.bad(name="")
        self.bad(category="x")
        self.bad(kind="ext4")

    def test_tidies(self):
        s = sh.clean(dict(SMB, id="tv", path="/media/TV shows/"))
        self.assertEqual((s["domain"], s["user"], s["path"]), ("WORK", "bob", "media/TV shows"))
        self.assertFalse(s["write"])
        self.assertEqual(sh.clean(dict(NFS, id="a", path="mnt/x/"))["path"], "/mnt/x")
        # Nobody named: no password is kept.
        self.assertEqual(sh.clean(dict(SMB, id="tv", user=""))["password"], "")

    def test_units(self):
        u = units(sh.clean(dict(NFS, id="films", path="/mnt/100% films")), 990, 990)
        m = u["mnt-kestrel-films.mount"]
        self.assertIn("What=10.1.30.54:/mnt/100%% films\n", m)
        self.assertIn("Where=/mnt/kestrel/films\n", m)
        self.assertRegex(m, r"Options=ro,soft,.*nosuid,nodev,noexec")
        u = units(sh.clean(dict(SMB, id="tv")), 990, 991)
        m = u["mnt-kestrel-tv.mount"]
        self.assertIn("What=//nas.local/media/TV shows\n", m)
        self.assertIn("uid=990,gid=991", m)
        self.assertNotIn("s3cret", m)

    def test_ids(self):
        self.assertEqual(sh.new_id("4K UHD films!", set()), "4k_uhd_films")
        self.assertEqual(sh.new_id("Films", {"films", "films_2"}), "films_3")
        self.assertEqual(sh.new_id("हिंदी", set()), "share")

    def test_mounts(self):
        m = sh.parse_mounts(MOUNTINFO)
        self.assertEqual(set(m), {"/mnt/kestrel/4k_uhd", "/mnt/nas3/Hindi Music"})
        self.assertEqual(m["/mnt/kestrel/4k_uhd"][2], False)

    def test_explains(self):
        self.assertIn("allow its address", sh.explain("mount.nfs: access denied by server while mounting", "nfs"))
        self.assertIn("password", sh.explain("mount error(13): Permission denied", "smb"))
        self.assertIn("does not answer", sh.explain("mount error(113): could not connect to 1.2.3.4", "smb"))
        self.assertIn("no such share", sh.explain("mount error(2): No such file or directory", "smb"))
        self.assertIn("cifs-utils", sh.explain("you might need a /sbin/mount.<type> helper program.", "smb"))


class List(Base):
    def test_add_change_remove(self):
        sid = self.sh.put(dict(NFS))
        self.assertEqual(sid, "4k_uhd")
        self.assertEqual(self.system.calls, [("restart", "--no-block", "kestrel-shares.service")])
        self.assertEqual(stat.S_IMODE(os.stat(self.sh.path).st_mode), 0o600)
        row = self.sh.info()["shares"][0]
        self.assertTrue(row["mounted"])
        self.assertEqual(row["at"], "/mnt/kestrel/4k_uhd")
        with self.assertRaises(ValueError):
            self.sh.put(dict(NFS, name="again"))
        self.sh.put(dict(NFS, name="Films"), sid)
        self.assertEqual(self.sh.load()[0]["id"], sid)  # its folder stays: Kodi's library knows it
        self.sh.delete(sid)
        self.assertEqual(self.sh.load(), [])
        with self.assertRaises(ValueError):
            self.sh.delete(sid)

    def test_password_stays_on_the_box(self):
        sid = self.sh.put(dict(SMB))
        self.assertNotIn("s3cret", json.dumps(self.sh.info()))
        self.assertTrue(self.sh.info()["shares"][0]["has_password"])
        change = {k: v for k, v in SMB.items() if k != "password"}
        self.sh.put(dict(change, name="Shows"), sid)
        self.assertEqual(self.sh.load()[0]["password"], "s3cret,x")
        for other in ({"host": "evil.example"}, {"user": "eve"}):
            with self.assertRaises(ValueError):
                self.sh.put(dict(change, **other), sid)

    def test_state(self):
        self.sh.put(dict(SMB))
        with open(self.sh.status_path, "w") as f:
            json.dump({"errors": {"tv": "mount error(13): Permission denied"}}, f)
        i = self.sh.info()
        self.assertFalse(i["shares"][0]["mounted"])
        self.assertIn("password", i["shares"][0]["error"])
        self.assertEqual([o["at"] for o in i["others"]], ["/mnt/kestrel/4k_uhd", "/mnt/nas3/Hindi Music"])
        self.sh.put({"kind": "folder", "name": "Hindi", "path": "/mnt/nas3/Hindi Music/", "category": "music"})
        i = self.sh.info()
        self.assertEqual(i["shares"][1]["at"], "/mnt/nas3/Hindi Music")
        self.assertNotIn("/mnt/nas3/Hindi Music", [o["at"] for o in i["others"]])

    def test_damaged_list(self):
        with open(self.sh.path, "w") as f:
            json.dump({"shares": [dict(NFS, id="ok"), {"id": 3}, "x", dict(NFS, id="ok")]}, f)
        self.assertEqual([s["id"] for s in self.sh.load()], ["ok"])

    def test_browse(self):
        calls = []

        def run(args, timeout=15):
            calls.append(args)
            if args[0].endswith("showmount"):
                return 0, "/mnt/NAS3/4KUHD   10.1.30.0/24\n/mnt/NAS3/My films (everyone)\n", ""
            with open(args[args.index("-A") + 1]) as f:
                self.assertIn("password=s3cret,x\n", f.read())
            return 0, "Disk|films|All films\nDisk|IPC|\nDisk|C$|\nIPC|IPC$|\n", ""

        self.sh.run = run
        have, sh.have = sh.have, lambda t: "/usr/bin/" + t
        self.addCleanup(setattr, sh, "have", have)
        r = self.sh.browse({"kind": "nfs", "host": "10.1.30.54"})["found"]
        self.assertEqual([x["path"] for x in r], ["/mnt/NAS3/4KUHD", "/mnt/NAS3/My films"])
        r = self.sh.browse({"kind": "smb", "host": "nas", "user": "bob", "password": "s3cret,x"})["found"]
        self.assertEqual([x["path"] for x in r], ["films", "IPC"])
        self.assertNotIn("s3cret,x", " ".join(calls[-1]))
        with self.assertRaises(ValueError):
            self.sh.browse({"kind": "nfs", "host": "--help"})

    def test_api(self):
        api = Api(None, Profiles(self.dir), shares=self.sh)
        code, r = api.handle("POST", "/api/shares", dict(NFS))
        self.assertEqual((code, r), (200, {"id": "4k_uhd"}))
        self.assertEqual(api.handle("POST", "/api/shares/item/4k_uhd", dict(NFS, name="F"))[0], 200)
        self.assertEqual(api.handle("GET", "/api/shares", None)[1]["shares"][0]["name"], "F")
        self.assertEqual(api.handle("POST", "/api/shares/retry", {})[0], 200)
        self.assertEqual(api.handle("DELETE", "/api/shares/item/4k_uhd", None)[0], 200)

        def denied(*a):
            raise PermissionError("no")
        self.system._systemctl = denied
        self.assertEqual(api.handle("POST", "/api/shares/retry", {})[0], 403)


class Mounting(Base):
    def setUp(self):
        super().setUp()
        self.calls, self.dead = [], set()
        self.units, self.rundir = os.path.join(self.dir, "units"), os.path.join(self.dir, "run")

        def run(*a, timeout=90):
            self.calls.append(a)
            if a[:2] == ("systemctl", "is-active"):
                return (3 if a[-1] in self.dead else 0), ""
            if a[0] == "journalctl":
                return 0, "Mounting...\nmount error(13): Permission denied\nRefer to the mount.cifs(8) manual page\nFailed"
            return 0, ""
        self.m = Mounter(self.sh.path, self.units, self.rundir, run,
                         lambda: types.SimpleNamespace(pw_uid=990, pw_gid=990))

    def did(self, *start):
        return [c for c in self.calls if c[:len(start)] == start]

    def test_apply(self):
        self.sh.put(dict(NFS))
        self.sh.put(dict(SMB))
        self.dead = {"mnt-kestrel-tv.mount"}
        err = self.m.apply()
        self.assertEqual(err, {"tv": "mount error(13): Permission denied"})
        self.assertEqual(len(os.listdir(self.units)), 4)
        cred = os.path.join(self.rundir, "tv.cred")
        self.assertEqual(stat.S_IMODE(os.stat(cred).st_mode), 0o600)
        self.assertIn(("systemctl", "start", "mnt-kestrel-4k_uhd.automount", "mnt-kestrel-tv.automount"), self.calls)
        # Again, nothing changed: nothing is unmounted (a film may be playing).
        self.calls.clear()
        self.m.apply()
        self.assertEqual(self.did("systemctl", "stop"), [])
        # A new password only: that share alone is mounted again.
        self.sh.put(dict(SMB, password="new"), "tv")
        self.calls.clear()
        self.m.apply()
        self.assertEqual(self.did("systemctl", "stop"),
                         [("systemctl", "stop", "mnt-kestrel-tv.automount", "mnt-kestrel-tv.mount")])
        self.sh.delete("tv")
        self.m.apply()
        self.assertEqual(sorted(os.listdir(self.units)), ["mnt-kestrel-4k_uhd.automount", "mnt-kestrel-4k_uhd.mount"])
        self.assertFalse(os.path.exists(cred))
        self.m.apply(clear=True)
        self.assertEqual(os.listdir(self.units), [])

    def test_nothing_to_do(self):
        os.mkdir(self.units)
        self.assertEqual(self.m.apply(), {})
        self.assertEqual(self.calls, [])

    def test_does_not_follow_links(self):
        os.symlink("/etc/passwd", self.sh.path)
        with self.assertRaises(OSError):
            read_config(self.sh.path)


def make_db(userdata, n=131):
    """Kodi 21's table of folders."""
    os.makedirs(os.path.join(userdata, "Database"), exist_ok=True)
    db = sqlite3.connect(os.path.join(userdata, "Database", f"MyVideos{n}.db"))
    db.execute("CREATE TABLE path ( idPath integer primary key, strPath text, strContent text, strScraper text, "
               "strHash text, scanRecursive integer, useFolderNames bool, strSettings text, noUpdate bool, "
               "exclude bool, allAudio bool, dateAdded text, idParentPath integer)")
    db.commit()
    return db


class KodiFiles(Base):
    def setUp(self):
        super().setUp()
        self.ud = os.path.join(self.dir, "userdata")
        os.mkdir(self.ud)
        self.state = {}

    def sync(self, *shares):
        want = sh.wanted_sources([sh.clean(dict(s, id=s.get("id") or sh.new_id(s["name"], set()))) for s in shares])
        self.state = ks.sync(want, self.state, self.ud)
        return self.state

    def sources(self):
        root = ET.parse(os.path.join(self.ud, "sources.xml")).getroot()
        return {(sec.tag, s.findtext("name"), s.findtext("path")) for sec in root for s in sec.findall("source")}

    def test_category(self):
        db = make_db(self.ud)
        music = {"kind": "folder", "name": "Hindi", "path": "/mnt/nas3/Hindi_Music", "category": "music"}
        st = self.sync(NFS, SMB, music, dict(NFS, name="no", path="/x", category="none"))
        self.assertEqual(self.sources(), {("video", "4K UHD", "/mnt/kestrel/4k_uhd/"), ("video", "TV", "/mnt/kestrel/tv/"),
                                          ("music", "Hindi", "/mnt/nas3/Hindi_Music/")})
        rows = {r[0]: r[1:] for r in db.execute("SELECT strPath, strContent, strScraper, scanRecursive FROM path")}
        self.assertEqual(rows, {"/mnt/kestrel/4k_uhd/": ("movies", "metadata.themoviedb.org.python", 2147483647),
                                "/mnt/kestrel/tv/": ("tvshows", "metadata.tvshows.themoviedb.org.python", 0)})
        self.assertEqual(len(st["scan"]), 3)
        # Chosen in Kodi afterwards: stays.
        db.execute("UPDATE path SET strScraper='mine', strSettings='<s/>' WHERE strContent='movies'")
        db.commit()
        self.sync(NFS, SMB, music)
        self.sync(dict(NFS, name="Films", id="4k_uhd"), SMB, music)
        self.assertEqual(db.execute("SELECT strScraper FROM path WHERE strContent='movies'").fetchone()[0], "mine")
        self.assertIn(("video", "Films", "/mnt/kestrel/4k_uhd/"), self.sources())
        # Another category here: changed. Another section: moved.
        self.sync(dict(NFS, category="pictures"), SMB, music)
        self.assertIn(("pictures", "4K UHD", "/mnt/kestrel/4k_uhd/"), self.sources())
        self.assertEqual(len(self.sources()), 3)
        self.assertEqual(db.execute("SELECT count(*) FROM path WHERE strContent='movies'").fetchone()[0], 0)
        self.sync()
        self.assertEqual(self.sources(), set())
        self.assertEqual(self.state["applied"], {})

    def test_kodis_own_sources_stay(self):
        db = make_db(self.ud)
        db.execute("INSERT INTO path (strPath, strContent, strScraper, useFolderNames) VALUES "
                   "('/mnt/nas3/4KUHD/', 'movies', 'mine', 0)")
        db.commit()
        with open(os.path.join(self.ud, "sources.xml"), "w") as f:
            f.write("<sources><video><default></default><source><name>UHD</name><path>/mnt/nas3/4KUHD/</path></source>"
                    "<source><name>Other</name><path>nfs://x/y/</path></source></video></sources>")
        before = self.sources()
        mine = {"kind": "folder", "name": "4K", "path": "/mnt/nas3/4KUHD", "category": "movies"}
        self.sync(mine)
        self.assertEqual(self.sources(), before)
        self.assertEqual(db.execute("SELECT strScraper FROM path").fetchone()[0], "mine")
        self.sync()
        self.assertEqual(self.sources(), before)  # not ours to remove

    def test_deleted_in_kodi_stays_deleted(self):
        make_db(self.ud)
        self.sync(NFS)
        with open(os.path.join(self.ud, "sources.xml"), "w") as f:
            f.write("<sources><video/></sources>")
        self.sync(NFS)
        self.assertEqual(self.sources(), set())

    def test_first_start(self):
        """Kodi never ran: the source now, the category at the next start."""
        st = self.sync(NFS)
        self.assertEqual(len(self.sources()), 1)
        self.assertIn("next time", st["error"])
        sh.write_json(self.sh.kodi_state, st)
        sh.write_json(self.sh.path, {"shares": [dict(NFS, id="4k_uhd")]})
        self.assertFalse(self.sh.kodi_done())
        db = make_db(self.ud)
        st = self.sync(NFS)
        self.assertEqual(st["error"], "")
        self.assertEqual(db.execute("SELECT strContent FROM path").fetchone()[0], "movies")
        self.assertEqual(len(self.sources()), 1)

    def test_unknown_library(self):
        os.makedirs(os.path.join(self.ud, "Database"))
        db = sqlite3.connect(os.path.join(self.ud, "Database", "MyVideos200.db"))
        db.execute("CREATE TABLE path (idPath integer primary key, strPath text)")
        db.commit()
        self.assertIn("set them in Kodi", self.sync(NFS)["error"])


class KodiRestart(Base):
    def setUp(self):
        super().setUp()
        self.now, self.pb, self.rpcs, self.scanning = 0.0, {"state": "menu", "path": ""}, [], False

        def rpc(method, params):
            self.rpcs.append((method, params))
            return {"Library.IsScanning": self.scanning} if "Booleans" in method else {"ok": "OK"}
        self.k = sh.Kodi(self.sh, self.system, lambda: self.pb, rpc, lambda: self.now)

    def tick(self, dt=5):
        self.now += dt
        return self.k.tick()

    def test_waits_for_the_film_then_scans(self):
        self.assertEqual(self.tick(), "")
        self.sh.put(dict(NFS))
        self.pb = {"state": "playing", "path": "/mnt/x.mkv"}
        for _ in range(10):
            self.assertEqual(self.tick(), "")
        self.pb = {"state": "menu", "path": ""}
        self.assertEqual(self.tick(), "restart")
        self.assertEqual(self.tick(), "")  # not every five seconds
        want = sh.wanted_sources(self.sh.load())
        sh.write_json(self.sh.kodi_state, {"applied": want, "scan": list(want)})
        self.scanning = True
        self.assertEqual(self.tick(), "")
        self.scanning = False
        self.assertEqual(self.tick(), "scan")
        self.assertEqual(self.rpcs[-1], ("VideoLibrary.Scan", {"directory": "/mnt/kestrel/4k_uhd/"}))
        self.assertEqual(self.tick(), "")
        self.assertEqual([c for c in self.system.calls if c == ("restart", "kestrel-kodi")], [("restart", "kestrel-kodi")])

    def test_gives_up(self):
        self.sh.put(dict(NFS))
        r = [self.tick(30) for _ in range(20)]
        self.assertEqual(r.count("restart"), 2)

    def test_leaves_a_stopped_kodi_alone(self):
        self.system.kodi = "inactive"
        self.sh.put(dict(NFS))
        self.assertEqual({self.tick(30) for _ in range(5)}, {""})

    def test_does_not_scan_an_unmounted_share(self):
        self.sh.put(dict(SMB))
        want = sh.wanted_sources(self.sh.load())
        sh.write_json(self.sh.kodi_state, {"applied": want, "scan": list(want)})
        self.assertEqual(self.tick(), "")
        self.assertEqual(self.rpcs, [])


if __name__ == "__main__":
    unittest.main()
