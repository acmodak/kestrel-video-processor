# SPDX-License-Identifier: GPL-3.0-or-later
"""Client for Kestrel's automation server (docs/automation.md): one TCP
connection kept open, commands answered in order, events in between.

No Home Assistant in here, so it can be tested and used on its own."""

from __future__ import annotations

import asyncio
from collections import deque
from collections.abc import Callable
import contextlib
from dataclasses import dataclass, field
import json
import logging
import time
from typing import Any

_LOGGER = logging.getLogger(__name__)

TIMEOUT = 8.0         # an answer; recalling a lens memory talks to the projector first
REFRESH = 30.0        # everything is read again this often: settings are not pushed
RETRY = (2, 5, 10, 30)
SECTIONS = ("tonemap", "look", "interp", "aspect", "scaling", "input", "subtitles", "audio", "compare")
LINE_LIMIT = 1 << 20  # GET can answer with a whole section of the settings


class KestrelError(Exception):
    """Kestrel refused a command."""


class CannotConnect(Exception):
    """No Kestrel at that address, or the connection broke."""


class InvalidAuth(Exception):
    """A password is needed, or the one given is wrong."""


@dataclass
class State:
    """What is known about the box."""

    version: str = ""
    engine: bool = False  # the picture engine answers (not while it restarts)
    hdr: str = ""
    aspect: str = ""
    playback: str = ""
    input: str = ""
    game: str = ""
    ratio: float | None = None
    width: int | None = None
    height: int | None = None
    fps: float | None = None
    position: float | None = None
    position_at: float = 0.0  # time.time() when the position was read
    duration: float | None = None
    title: str = ""
    input_name: str = ""
    lock: str = ""
    inputs: list[str] = field(default_factory=list)
    profiles: list[str] = field(default_factory=list)
    info: dict[str, str] = field(default_factory=dict)  # INFO: signal in, signal out
    settings: dict[str, Any] = field(default_factory=dict)  # "tonemap.brightness": 0.0


def _number(text: str) -> float | None:
    try:
        n = float(text)
    except ValueError:
        return None
    return n or None


class KestrelClient:
    """Keeps the connection up and the state current."""

    def __init__(self, host: str, port: int, password: str = "") -> None:
        self.host, self.port, self.password = host, port, password
        self.state = State()
        self.connected = False
        self.on_update: Callable[[], None] = lambda: None
        self.on_auth_failed: Callable[[], None] = lambda: None
        self._reader: asyncio.StreamReader | None = None
        self._writer: asyncio.StreamWriter | None = None
        self._waiting: deque[asyncio.Future[str]] = deque()
        self._read_task: asyncio.Task | None = None
        self._run_task: asyncio.Task | None = None
        self._refresh_now = asyncio.Event()

    # ---- connection ---------------------------------------------------------

    async def connect(self) -> None:
        """Connect, sign in and read everything once."""
        try:
            async with asyncio.timeout(TIMEOUT):
                self._reader, self._writer = await asyncio.open_connection(
                    self.host, self.port, limit=LINE_LIMIT
                )
                hello = await self._reader.readline()
        except (OSError, TimeoutError, ValueError) as err:
            await self._close()
            raise CannotConnect(str(err) or "no answer") from err
        if not hello.startswith(b"OK Kestrel"):
            await self._close()
            raise CannotConnect("something else answers on that port")
        self._read_task = asyncio.create_task(self._read())
        try:
            if self.password:
                try:
                    await self.command(f"AUTH {self.password}")
                except KestrelError as err:
                    raise InvalidAuth(str(err)) from err
            self.state.version = (await self.command("HELLO")).removeprefix("Kestrel").strip()
            await self.refresh()
        except BaseException:
            await self._close()
            raise
        self.connected = True

    def start(self) -> None:
        """Keep the connection up from now on."""
        self._run_task = asyncio.create_task(self._run())

    async def stop(self) -> None:
        """Close for good."""
        if self._run_task:
            self._run_task.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await self._run_task
            self._run_task = None
        await self._close()

    async def _close(self) -> None:
        self.connected = False
        task, self._read_task = self._read_task, None
        if task and task is not asyncio.current_task():
            task.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await task
        writer, self._writer = self._writer, None
        if writer:
            writer.close()
            with contextlib.suppress(OSError, TimeoutError):
                async with asyncio.timeout(1):
                    await writer.wait_closed()
        self._fail_waiting()

    def _fail_waiting(self) -> None:
        while self._waiting:
            fut = self._waiting.popleft()
            if not fut.done():
                fut.set_exception(CannotConnect("connection closed"))

    async def _run(self) -> None:
        tries = 0
        while True:
            try:
                if not self.connected:
                    await self.connect()
                    _LOGGER.info("Connected to Kestrel at %s", self.host)
                    tries = 0
                    self.on_update()
                with contextlib.suppress(TimeoutError):
                    async with asyncio.timeout(REFRESH):
                        await self._refresh_now.wait()
                self._refresh_now.clear()
                if self.connected:
                    await self.refresh()
                    self.on_update()
            except InvalidAuth:
                # Trying again with the same password would lock this address out.
                await self._close()
                self.on_update()
                self.on_auth_failed()
                return
            except (CannotConnect, KestrelError) as err:
                was = self.connected
                await self._close()
                if was or tries == 0:
                    _LOGGER.info("Kestrel at %s not reachable: %s", self.host, err)
                    self.on_update()
                await asyncio.sleep(RETRY[min(tries, len(RETRY) - 1)])
                tries += 1

    async def _read(self) -> None:
        assert self._reader
        try:
            while raw := await self._reader.readline():
                line = raw.decode(errors="replace").rstrip("\r\n")
                if line.startswith("EVENT "):
                    self._event(line)
                elif self._waiting:
                    fut = self._waiting.popleft()
                    if not fut.done():
                        fut.set_result(line)
        except (OSError, ValueError) as err:
            _LOGGER.debug("Connection lost: %s", err)
        self._fail_waiting()
        if self.connected:
            self.connected = False
            self.on_update()
            self._refresh_now.set()  # the run task reconnects

    # ---- commands -----------------------------------------------------------

    async def command(self, line: str) -> str:
        """Send one command; returns what follows OK."""
        if "\n" in line or "\r" in line:
            raise KestrelError("one command at a time")
        if not line.strip():
            raise KestrelError("empty command")
        if not self._writer or not self._read_task or self._read_task.done():
            raise CannotConnect("not connected")
        fut: asyncio.Future[str] = asyncio.get_running_loop().create_future()
        # Answers come in the order of the commands, so a slow one may not be
        # skipped: after a timeout the connection is started afresh.
        self._waiting.append(fut)
        writer = self._writer
        try:
            async with asyncio.timeout(TIMEOUT):
                writer.write((line + "\r\n").encode())
                await writer.drain()
                reply = await fut
        except (OSError, TimeoutError) as err:
            writer.close()
            raise CannotConnect("no answer") from err
        if reply.startswith("ERROR"):
            msg = reply.removeprefix("ERROR").strip()
            if msg.startswith("password needed"):
                raise InvalidAuth(msg)
            raise KestrelError(msg)
        return reply.removeprefix("OK").removeprefix(" ")

    async def _try(self, line: str) -> str | None:
        """A command an older Kestrel may not have, or that needs the engine."""
        try:
            return await self.command(line)
        except KestrelError as err:
            _LOGGER.debug("%s: %s", line, err)
            return None

    def refresh_soon(self) -> None:
        """Read everything again now (after a command that is not pushed)."""
        self._refresh_now.set()

    async def refresh(self) -> None:
        """Read everything."""
        s = self.state
        name = await self._try("INPUT")
        s.engine = name is not None  # the first one that asks the engine
        for item in (await self.command("STATUS")).split():
            key, _, value = item.partition("=")
            value = "" if value == "-" else value
            if key in ("hdr", "aspect", "playback", "input", "game"):
                setattr(s, key, value)
            elif key in ("ratio", "fps", "position", "duration"):
                setattr(s, key, _number(value))
            elif key in ("width", "height"):
                n = _number(value)
                setattr(s, key, int(n) if n else None)
        s.position_at = time.time()
        if not s.engine:
            return
        s.input_name = "" if name == "-" else name or ""
        title = await self._try("TITLE")
        s.title = "" if title in (None, "-") else title
        lock = await self._try("ASPECT")  # "auto 2.39", "ratio 2.39"
        if lock:
            s.lock = lock if lock.startswith("ratio") else lock.split()[0]
        s.inputs = [i for i in (await self._try("INPUTS") or "").split("\t") if i]
        s.profiles = [p for p in (await self._try("PROFILES") or "").split("\t") if p]
        info = await self._try("INFO") or ""
        pairs = (item.partition("=") for item in info.split())
        s.info = {key: value for key, _, value in pairs if value != "-"}
        for section in SECTIONS:
            with contextlib.suppress(ValueError, AttributeError):
                values = json.loads(await self._try(f"GET {section}") or "{}")
                s.settings.update({f"{section}.{key}": v for key, v in values.items()})
        # Not the whole section: it holds the projector's password.
        with contextlib.suppress(ValueError):
            s.settings["projector.follow"] = json.loads(await self._try("GET projector.follow") or "null")

    def _event(self, line: str) -> None:
        _, name, *rest = line.split(" ", 2)
        value = rest[0] if rest else ""
        s = self.state
        if name == "aspect":  # with the ratio
            s.aspect, _, ratio = value.partition(" ")
            s.ratio = _number(ratio)
        elif name in ("hdr", "playback", "input", "game", "lock"):
            setattr(s, name, value)
        elif name == "ratio":
            s.ratio = _number(value)
        elif name == "signal":
            s.info["signal"] = value
        elif name == "motion":
            s.settings["interp.enabled"] = value == "on"
        elif name == "brightness":
            s.settings["tonemap.brightness"] = _number(value) or 0.0
        elif name in ("format", "output"):
            pass  # read with the rest
        elif name in ("input_name", "title"):
            setattr(s, name, "" if value == "-" else value)
        else:
            return
        if name in ("playback", "input", "input_name", "title", "hdr", "format", "output"):
            # Length, position and the settings of an input are not pushed.
            self._refresh_now.set()
        if self.connected:
            self.on_update()
