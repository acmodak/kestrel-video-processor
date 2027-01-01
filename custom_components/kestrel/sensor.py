# SPDX-License-Identifier: GPL-3.0-or-later
"""What is playing and how it is shown."""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
from datetime import datetime, timedelta

from homeassistant.components.sensor import (
    SensorDeviceClass,
    SensorEntity,
    SensorEntityDescription,
)
from homeassistant.const import EntityCategory, UnitOfFrequency, UnitOfTime
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback
from homeassistant.util import dt as dt_util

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


def _info(name: str) -> Callable[[State], float | None]:
    def value(s: State) -> float | None:
        text = s.info.get(name)
        return float(text) if text else None

    return value


def _out_size(s: State) -> str | None:
    i = s.info
    return f"{i['out_width']}x{i['out_height']}" if "out_width" in i and "out_height" in i else None


DIAGNOSTIC = EntityCategory.DIAGNOSTIC
NITS = "cd/m²"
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
    KestrelSensor(
        key="detected_ratio", suggested_display_precision=2, entity_category=DIAGNOSTIC,
        value=_info("detected"),
    ),
    KestrelSensor(
        key="mastering", native_unit_of_measurement=NITS, entity_category=DIAGNOSTIC,
        suggested_display_precision=0, value=_info("mastering_nits"),
    ),
    KestrelSensor(
        key="max_cll", native_unit_of_measurement=NITS, entity_category=DIAGNOSTIC,
        suggested_display_precision=0, value=_info("max_cll"),
    ),
    KestrelSensor(
        key="max_fall", native_unit_of_measurement=NITS, entity_category=DIAGNOSTIC,
        suggested_display_precision=0, value=_info("max_fall"),
    ),
    KestrelSensor(key="output_resolution", entity_category=DIAGNOSTIC, value=_out_size),
    KestrelSensor(
        key="output_rate", native_unit_of_measurement=UnitOfFrequency.HERTZ,
        suggested_display_precision=3, entity_category=DIAGNOSTIC, value=_info("out_hz"),
    ),
    KestrelSensor(
        key="output_mode", device_class=ENUM, options=["sdr_bt709", "sdr_bt2020", "hdr10"],
        entity_category=DIAGNOSTIC, value=lambda s: s.info.get("out_mode"),
    ),
    KestrelSensor(
        key="delay", native_unit_of_measurement=UnitOfTime.MILLISECONDS,
        suggested_display_precision=0, entity_category=DIAGNOSTIC, value=_info("delay_ms"),
    ),
)


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entities."""
    add([*(Sensor(entry, d) for d in SENSORS), FilmEnds(entry, "film_ends")])


class FilmEnds(KestrelEntity, SensorEntity):
    """When the film will be over, for lights before the credits."""

    _attr_translation_key = "film_ends"
    _attr_device_class = SensorDeviceClass.TIMESTAMP
    _ends: datetime | None = None

    @property
    def native_value(self) -> datetime | None:
        """Only while it plays; moves when somebody pauses or jumps."""
        s = self.data
        if s.input != "file" or s.playback != "playing" or not s.duration:
            self._ends = None
            return None
        left = timedelta(seconds=s.duration - (s.position or 0))
        ends = dt_util.utc_from_timestamp(s.position_at) + left
        # A second more or less from one look to the next is no news.
        if self._ends is None or abs(ends - self._ends) > timedelta(seconds=5):
            self._ends = ends.replace(microsecond=0)
        return self._ends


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
