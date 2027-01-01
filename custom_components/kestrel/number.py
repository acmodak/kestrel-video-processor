# SPDX-License-Identifier: GPL-3.0-or-later
"""Tone mapping brightness."""

from __future__ import annotations

from homeassistant.components.number import NumberEntity, NumberMode
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry
from .entity import KestrelEntity

PARALLEL_UPDATES = 0


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entity."""
    add([Brightness(entry, "brightness")])


class Brightness(KestrelEntity, NumberEntity):
    """How bright HDR is tone mapped, in stops. Live until saved."""

    _attr_translation_key = "brightness"
    _attr_native_min_value = -2
    _attr_native_max_value = 2
    _attr_native_step = 0.05
    _attr_mode = NumberMode.SLIDER

    @property
    def native_value(self) -> float | None:
        """The setting."""
        level = self.data.brightness
        return None if level is None else round(level, 2)

    async def async_set_native_value(self, value: float) -> None:
        """Change it."""
        await self.send(f"SET tonemap.brightness {value:g}")
