# SPDX-License-Identifier: GPL-3.0-or-later
"""Settings that are on or off. Live until saved."""

from __future__ import annotations

from typing import Any

from homeassistant.components.switch import SwitchEntity
from homeassistant.const import EntityCategory
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry
from .entity import KestrelEntity

PARALLEL_UPDATES = 0
SWITCHES = {"motion": "interp.enabled", "tone_mapping": "tonemap.enabled", "deband": "scaling.deband"}


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entities."""
    add(Switch(entry, key, path) for key, path in SWITCHES.items())


class Switch(KestrelEntity, SwitchEntity):
    """One setting."""

    def __init__(self, entry: KestrelConfigEntry, key: str, path: str) -> None:
        super().__init__(entry, key)
        self._path = path
        self._attr_translation_key = key
        if key != "motion":
            self._attr_entity_category = EntityCategory.CONFIG

    @property
    def is_on(self) -> bool | None:
        """The setting."""
        return self.data.settings.get(self._path)

    async def async_turn_on(self, **kwargs: Any) -> None:
        """On."""
        await self.send(f"SET {self._path} true")

    async def async_turn_off(self, **kwargs: Any) -> None:
        """Off."""
        await self.send(f"SET {self._path} false")
