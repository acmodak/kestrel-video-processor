# SPDX-License-Identifier: GPL-3.0-or-later
"""Game mode, the HDMI signal and unsaved changes."""

from __future__ import annotations

from homeassistant.components.binary_sensor import BinarySensorDeviceClass, BinarySensorEntity
from homeassistant.const import EntityCategory
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry
from .entity import KestrelEntity

PARALLEL_UPDATES = 0


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entity."""
    add([GameMode(entry, "game"), Signal(entry, "signal"), Unsaved(entry, "unsaved")])


class GameMode(KestrelEntity, BinarySensorEntity):
    """Game mode in effect."""

    _attr_translation_key = "game"

    @property
    def is_on(self) -> bool | None:
        """On while Kestrel uses its shortest delay."""
        return {"on": True, "off": False}.get(self.data.game)


class Signal(KestrelEntity, BinarySensorEntity):
    """A signal on the HDMI input in use; unknown for films and Kodi."""

    _attr_translation_key = "signal"
    _attr_device_class = BinarySensorDeviceClass.CONNECTIVITY
    _attr_entity_category = EntityCategory.DIAGNOSTIC

    @property
    def is_on(self) -> bool | None:
        """Found."""
        return {"locked": True, "none": False}.get(self.data.info.get("signal", ""))


class Unsaved(KestrelEntity, BinarySensorEntity):
    """Settings changed since the last save."""

    _attr_translation_key = "unsaved"
    _attr_entity_category = EntityCategory.DIAGNOSTIC

    @property
    def is_on(self) -> bool | None:
        """There are some."""
        return {"yes": True, "no": False}.get(self.data.info.get("unsaved", ""))
