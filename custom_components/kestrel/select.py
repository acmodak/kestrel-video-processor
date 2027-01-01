# SPDX-License-Identifier: GPL-3.0-or-later
"""Shape lock and profiles."""

from __future__ import annotations

from homeassistant.components.select import SelectEntity
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry
from .const import LOCK_MODES, LOCK_RATIOS
from .entity import KestrelEntity

PARALLEL_UPDATES = 0


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entities."""
    add([ShapeLock(entry, "lock"), Profile(entry, "profile")])


class ShapeLock(KestrelEntity, SelectEntity):
    """Follow the film's shape, or hold one."""

    _attr_translation_key = "lock"

    @property
    def options(self) -> list[str]:
        """The usual shapes, and the one in use if it is another."""
        out = [*LOCK_MODES, *LOCK_RATIOS]
        now = self.current_option
        return out if now is None or now in out else [*out, now]

    @property
    def current_option(self) -> str | None:
        """auto, hold, widen or the ratio."""
        return self.data.lock.removeprefix("ratio ") or None

    async def async_select_option(self, option: str) -> None:
        """Lock, or let go."""
        await self.send(f"ASPECT {option}")


class Profile(KestrelEntity, SelectEntity):
    """Load a profile. Kestrel does not keep track of which one was loaded
    last (any setting may have changed since), so none is shown as chosen."""

    _attr_translation_key = "profile"
    _attr_current_option = None

    @property
    def options(self) -> list[str]:
        """The profiles on the box."""
        return self.data.profiles

    async def async_select_option(self, option: str) -> None:
        """Load it."""
        await self.send(f"PROFILE {option}")
