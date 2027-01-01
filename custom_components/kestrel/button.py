# SPDX-License-Identifier: GPL-3.0-or-later
"""The projector's lens memories, and saving the settings."""

from __future__ import annotations

from homeassistant.components.button import ButtonEntity
from homeassistant.const import EntityCategory
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry
from .const import LENS_MEMORIES
from .entity import KestrelEntity

PARALLEL_UPDATES = 0


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entities."""
    add([SaveButton(entry, "save"), UndoButton(entry, "undo"), *(LensButton(entry, n + 1) for n in range(LENS_MEMORIES))])


class SaveButton(KestrelEntity, ButtonEntity):
    """Keep the settings as they are now."""

    _attr_translation_key = "save"
    _attr_entity_category = EntityCategory.CONFIG

    async def async_press(self) -> None:
        """Save."""
        await self.send("SAVE", refresh=False)


class UndoButton(KestrelEntity, ButtonEntity):
    """Back to the settings as last saved."""

    _attr_translation_key = "undo"
    _attr_entity_category = EntityCategory.CONFIG

    async def async_press(self) -> None:
        """Undo."""
        await self.send("REVERT")


class LensButton(KestrelEntity, ButtonEntity):
    """Recall a lens memory. Off at first: most rooms have no such projector."""

    _attr_translation_key = "lens"
    _attr_entity_registry_enabled_default = False

    def __init__(self, entry: KestrelConfigEntry, number: int) -> None:
        super().__init__(entry, f"lens_{number}")
        self._number = number
        self._attr_translation_placeholders = {"number": str(number)}

    async def async_press(self) -> None:
        """Recall it."""
        await self.send(f"LENS {self._number}", refresh=False)
