# SPDX-License-Identifier: GPL-3.0-or-later
"""Game mode."""

from __future__ import annotations

from homeassistant.components.binary_sensor import BinarySensorEntity
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry
from .entity import KestrelEntity

PARALLEL_UPDATES = 0


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entity."""
    add([GameMode(entry, "game")])


class GameMode(KestrelEntity, BinarySensorEntity):
    """Game mode in effect."""

    _attr_translation_key = "game"

    @property
    def is_on(self) -> bool | None:
        """On while Kestrel uses its shortest delay."""
        return {"on": True, "off": False}.get(self.data.game)
