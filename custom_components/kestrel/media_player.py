# SPDX-License-Identifier: GPL-3.0-or-later
"""The box as a player: films, and the inputs."""

from __future__ import annotations

from datetime import datetime

from homeassistant.components.media_player import (
    MediaPlayerDeviceClass,
    MediaPlayerEntity,
    MediaPlayerEntityFeature as Feature,
    MediaPlayerState,
    MediaType,
)
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback
from homeassistant.util import dt as dt_util

from . import KestrelConfigEntry
from .entity import KestrelEntity

PARALLEL_UPDATES = 0


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entity."""
    add([KestrelPlayer(entry, "player")])


class KestrelPlayer(KestrelEntity, MediaPlayerEntity):
    """Play, pause, stop and seek work for films Kestrel plays itself; an HDMI
    source is controlled at the source."""

    _attr_name = None
    _attr_device_class = MediaPlayerDeviceClass.RECEIVER

    @property
    def _film(self) -> bool:
        return self.data.input == "file" and self.data.playback in ("playing", "paused", "ended")

    @property
    def supported_features(self) -> Feature:
        """What can be done now."""
        f = Feature(0)
        if self.data.inputs:
            f |= Feature.SELECT_SOURCE
        if self._film:
            f |= Feature.PLAY | Feature.PAUSE | Feature.STOP | Feature.SEEK
        return f

    @property
    def state(self) -> MediaPlayerState:
        """Kestrel's playback state."""
        return {
            "playing": MediaPlayerState.PLAYING,
            "paused": MediaPlayerState.PAUSED,
            "menu": MediaPlayerState.ON,
        }.get(self.data.playback, MediaPlayerState.IDLE)

    @property
    def source_list(self) -> list[str]:
        """The inputs by name (Input page of the web UI)."""
        return self.data.inputs

    @property
    def source(self) -> str | None:
        """The input in use."""
        return self.data.input_name or None

    @property
    def media_content_type(self) -> MediaType | None:
        """Films only."""
        return MediaType.VIDEO if self._film else None

    @property
    def media_title(self) -> str | None:
        """The film, from its file name."""
        return (self.data.title or None) if self._film else None

    @property
    def media_duration(self) -> int | None:
        """Length in seconds."""
        return int(self.data.duration) if self._film and self.data.duration else None

    @property
    def media_position(self) -> int | None:
        """Position in seconds, as of media_position_updated_at."""
        return int(self.data.position or 0) if self._film else None

    @property
    def media_position_updated_at(self) -> datetime | None:
        """When that was."""
        return dt_util.utc_from_timestamp(self.data.position_at) if self._film else None

    async def async_media_play(self) -> None:
        """Play."""
        await self.send("PLAY")

    async def async_media_pause(self) -> None:
        """Pause."""
        await self.send("PAUSE")

    async def async_media_stop(self) -> None:
        """Stop the film."""
        await self.send("STOP")

    async def async_media_seek(self, position: float) -> None:
        """Jump."""
        await self.send(f"SEEK {max(0.0, position):.1f}")

    async def async_select_source(self, source: str) -> None:
        """Choose an input."""
        await self.send(f"INPUT {source}")
