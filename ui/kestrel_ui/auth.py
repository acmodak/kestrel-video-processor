# SPDX-License-Identifier: GPL-3.0-or-later
"""Optional password for the web UI, the REST API and the automation server.

No password is set at first, and then everything works as before. Once one
is set (web UI → Security, or `python3 -m kestrel_ui --set-password`):

  - The web page asks for it and keeps the browser signed in for 30 days
    (a signed, HttpOnly, SameSite=Strict cookie).
  - Scripts send it with HTTP Basic authentication (any user name):
    curl -u :PASSWORD http://box:8080/api/status
  - The automation server wants `AUTH <password>` once per connection.

Only a scrypt hash is kept, in /var/lib/kestrel/auth.json (mode 600), with a
random key that signs sessions. Changing or removing the password makes a
new key, which signs everyone else out. Forgotten it? On the box:
`sudo -u kestrel python3 -m kestrel_ui --clear-password` (or delete the file).

Wrong passwords are slowed down: after 5 failures within a minute from one
address, that address must wait a minute.
"""

import base64
import hashlib
import hmac
import json
import os
import secrets
import threading
import time

from . import logs

log = logs.get("auth")

SESSION_DAYS = 30
COOKIE = "kestrel_session"
MAX_FAILS = 5
FAIL_WINDOW_S = 60
MIN_LENGTH = 6
_SCRYPT = {"n": 2 ** 14, "r": 8, "p": 1, "dklen": 32}


def _hash(password, salt):
    return hashlib.scrypt(password.encode(), salt=salt, **_SCRYPT)


class Auth:
    def __init__(self, path, clock=time.time):
        self.path = path
        self.clock = clock
        self.lock = threading.Lock()
        self.fails = {}  # address -> [times]
        self._mtime = None
        self._data = self._load()

    @property
    def data(self):
        # Pick up a password set or cleared from the command line while running.
        try:
            m = os.stat(self.path).st_mtime_ns
        except OSError:
            m = None
        if m != self._mtime:
            self._data = self._load()
        return self._data

    @data.setter
    def data(self, d):
        self._data = d
        try:
            self._mtime = os.stat(self.path).st_mtime_ns
        except OSError:
            self._mtime = None

    def _load(self):
        try:
            self._mtime = os.stat(self.path).st_mtime_ns
        except OSError:
            self._mtime = None
        try:
            with open(self.path) as f:
                d = json.load(f)
            if all(isinstance(d.get(k), str) for k in ("hash", "salt", "secret")):
                return d
        except (OSError, ValueError):
            pass
        return None

    @property
    def required(self):
        return self.data is not None

    # ---- password -------------------------------------------------------------------

    def check(self, password):
        d = self.data
        if d is None:
            return True
        if not isinstance(password, str):
            return False
        return hmac.compare_digest(_hash(password, bytes.fromhex(d["salt"])).hex(), d["hash"])

    def set_password(self, password):
        """Set a new password ("" or None removes it). Everyone is signed out."""
        with self.lock:
            if not password:
                self.data = None
                try:
                    os.remove(self.path)
                except FileNotFoundError:
                    pass
                log.info("password removed: the web UI and the automation server are open")
                return
            if len(password) < MIN_LENGTH:
                raise ValueError(f"use at least {MIN_LENGTH} characters")
            salt = secrets.token_bytes(16)
            d = {"hash": _hash(password, salt).hex(), "salt": salt.hex(), "secret": secrets.token_hex(32)}
            os.makedirs(os.path.dirname(self.path) or ".", exist_ok=True)
            tmp = self.path + ".tmp"
            fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            with os.fdopen(fd, "w") as f:
                json.dump(d, f)
            os.replace(tmp, self.path)
            self.data = d
        log.info("password set: every other browser and connection is signed out")

    # ---- sessions -------------------------------------------------------------------

    def _sign(self, msg):
        return hmac.new(bytes.fromhex(self.data["secret"]), msg.encode(), hashlib.sha256).hexdigest()

    def new_session(self):
        expiry = int(self.clock()) + SESSION_DAYS * 86400
        msg = f"{expiry}.{secrets.token_hex(8)}"
        return f"{msg}.{self._sign(msg)}"

    def session_ok(self, token):
        if self.data is None:
            return True
        try:
            expiry, nonce, sig = token.split(".")
            if int(expiry) < self.clock():
                return False
            return hmac.compare_digest(self._sign(f"{expiry}.{nonce}"), sig)
        except (ValueError, AttributeError):
            return False

    def cookie(self, token, secure=False):
        attrs = f"{COOKIE}={token}; Path=/; HttpOnly; SameSite=Strict; Max-Age={SESSION_DAYS * 86400}"
        return attrs + ("; Secure" if secure else "")

    @staticmethod
    def clear_cookie():
        return f"{COOKIE}=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0"

    # ---- requests -------------------------------------------------------------------

    def request_ok(self, headers, addr=""):
        """A request carries a valid session cookie or HTTP Basic password
        (Basic attempts count towards the slow-down like sign-ins)."""
        if self.data is None:
            return True
        for part in (headers.get("Cookie") or "").split(";"):
            k, _, v = part.strip().partition("=")
            if k == COOKIE and self.session_ok(v):
                return True
        h = headers.get("Authorization") or ""
        if h.startswith("Basic "):
            try:
                _, _, pw = base64.b64decode(h[6:]).decode().partition(":")
                return self.attempt(addr, pw)
            except ValueError:
                return False
        return False

    def blocked(self, addr):
        """True while an address has too many recent failures."""
        now = self.clock()
        with self.lock:
            f = [t for t in self.fails.get(addr, []) if now - t < FAIL_WINDOW_S]
            self.fails[addr] = f
            return len(f) >= MAX_FAILS

    def attempt(self, addr, password):
        """Check a password from addr, counting failures. Returns True if right."""
        if self.blocked(addr):
            return False
        ok = self.check(password)
        if not ok:
            with self.lock:
                self.fails.setdefault(addr, []).append(self.clock())
            if self.blocked(addr):
                log.warning("%s: %d wrong passwords within %d s; refused for a minute", addr or "?", MAX_FAILS,
                            FAIL_WINDOW_S)
            else:
                log.warning("wrong password from %s", addr or "?")
        else:
            with self.lock:
                self.fails.pop(addr, None)
        return ok
