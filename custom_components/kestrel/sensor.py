# SPDX-License-Identifier: GPL-3.0-or-later
"""What is playing and how it is shown."""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass

from homeassistant.components.sensor import (
    SensorDeviceClass,
    SensorEntity,
    SensorEntityDescription,
)
from homeassistant.const import UnitOfFrequency
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry
from .client import State
from .entity import KestrelEntity

PARALLEL_UPDATES = 0


@dataclass(frozen=True, kw_only=True)
class KestrelSensor(SensorEntityDescription):
    """A sensor and where its value comes from."""

    value: Callable[[State], str | float | None]


def _shown(s: State) -> bool:
    return s.playback in ("playing", "paused")


def _size(s: State) -> str | None:
    return f"{s.width}x{s.height}" if _shown(s) and s.width and s.height else None


ENUM = SensorDeviceClass.ENUM
SENSORS = (
    KestrelSensor(
        key="content", device_class=ENUM, options=["hdr", "sdr"],
        value=lambda s: s.hdr if _shown(s) else None,
    ),
    KestrelSensor(
        key="shape", device_class=ENUM, options=["narrow", "medium", "wide"],
        value=lambda s: s.aspect if _shown(s) else None,
    ),
    KestrelSensor(
        key="playback", device_class=ENUM,
        options=["playing", "paused", "ended", "menu", "idle"],
        value=lambda s: s.playback,
    ),
    KestrelSensor(
        key="input", device_class=ENUM,
        options=["file", "decklink", "v4l2", "kodi", "patterns", "testpattern", "idle"],
        value=lambda s: s.input,
    ),
    KestrelSensor(
        key="ratio", suggested_display_precision=2, value=lambda s: s.ratio if _shown(s) else None
    ),
    KestrelSensor(key="resolution", value=_size),
    KestrelSensor(
        key="frame_rate",
        native_unit_of_measurement=UnitOfFrequency.HERTZ,
        suggested_display_precision=3,
        value=lambda s: s.fps if _shown(s) else None,
    ),
)


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entities."""
    add(Sensor(entry, d) for d in SENSORS)


class Sensor(KestrelEntity, SensorEntity):
    """One value."""

    entity_description: KestrelSensor

    def __init__(self, entry: KestrelConfigEntry, description: KestrelSensor) -> None:
        super().__init__(entry, description.key)
        self.entity_description = description
        self._attr_translation_key = description.key

    @property
    def native_value(self) -> str | float | None:
        """The value; unknown for one this version has no name for."""
        value = self.entity_description.value(self.data)
        options = self.entity_description.options
        return value if options is None or value in options else None
