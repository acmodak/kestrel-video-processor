# SPDX-License-Identifier: GPL-3.0-or-later
"""Client for kestreld's control socket (newline-delimited JSON over a Unix socket)."""

import json
import socket
import threading


class EngineError(Exception):
    pass


class EngineClient:
    def __init__(self, path, timeout=2.0):
        self.path = path
        self.timeout = timeout
        self._sock = None
        self._buf = b""
        self._lock = threading.Lock()

    def _connect(self):
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.settimeout(self.timeout)
        s.connect(self.path)
        self._sock = s
        self._buf = b""

    def _close(self):
        if self._sock:
            try:
                self._sock.close()
            except OSError:
                pass
        self._sock = None

    def call(self, cmd, **args):
        """Send one command; returns the response dict. Reconnects once on failure."""
        req = dict(args, cmd=cmd)
        line = (json.dumps(req) + "\n").encode()
        with self._lock:
            for attempt in (0, 1):
                try:
                    if self._sock is None:
                        self._connect()
                    self._sock.sendall(line)
                    while b"\n" not in self._buf:
                        chunk = self._sock.recv(1 << 16)
                        if not chunk:
                            raise ConnectionError("engine closed the connection")
                        self._buf += chunk
                    resp, self._buf = self._buf.split(b"\n", 1)
                    return json.loads(resp)
                except (OSError, ConnectionError, ValueError) as e:
                    self._close()
                    if attempt == 1:
                        raise EngineError(f"engine not reachable at {self.path}: {e}") from e
        raise EngineError("unreachable")
