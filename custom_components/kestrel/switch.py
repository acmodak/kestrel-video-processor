# SPDX-License-Identifier: GPL-3.0-or-later
"""Motion interpolation."""

from __future__ import annotations

from typing import Any

from homeassistant.components.switch import SwitchEntity
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry
from .entity import KestrelEntity

PARALLEL_UPDATES = 0


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entity."""
    add([Motion(entry, "motion")])


class Motion(KestrelEntity, SwitchEntity):
    """Smooth motion. Live until saved."""

    _attr_translation_key = "motion"

    @property
    def is_on(self) -> bool | None:
        """The setting."""
        return self.data.motion

    async def async_turn_on(self, **kwargs: Any) -> None:
        """Make in-between frames."""
        await self.send("SET interp.enabled true")

    async def async_turn_off(self, **kwargs: Any) -> None:
        """Only the film's own frames."""
        await self.send("SET interp.enabled false")
