# SPDX-License-Identifier: GPL-3.0-or-later
"""Shape lock, profiles, and settings that are a choice."""

from __future__ import annotations

from homeassistant.components.select import SelectEntity
from homeassistant.const import EntityCategory
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry
from .const import LOCK_MODES, LOCK_RATIOS, PATTERNS
from .entity import KestrelEntity

PARALLEL_UPDATES = 0
CHOICES = {
    "fill": ("aspect.mode", ("fit", "fill_height", "fill_width", "nls", "crop_fill")),
    "curve": (
        "tonemap.curve",
        ("kestrel", "spline", "bt2390", "bt2446a", "reinhard", "mobius", "hable", "clip"),
    ),
    "upscaler": ("scaling.ai_upscaler", ("off", "artcnn_c4f16", "artcnn_c4f32")),
    "game_mode": ("input.game_mode", ("auto", "on", "off")),
    "subtitles": ("subtitles.mode", ("auto", "off", "forced", "on")),
    "lens_follow": ("projector.follow", ("film", "always", "off")),
    "compare": ("compare.mode", ("off", "original")),
}


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entities."""
    add(
        [
            ShapeLock(entry, "lock"),
            Profile(entry, "profile"),
            Pattern(entry, "pattern"),
            *(Choice(entry, key, path, options) for key, (path, options) in CHOICES.items()),
        ]
    )


class Choice(KestrelEntity, SelectEntity):
    """One setting. Live until saved."""

    _attr_entity_category = EntityCategory.CONFIG

    def __init__(
        self, entry: KestrelConfigEntry, key: str, path: str, options: tuple[str, ...]
    ) -> None:
        super().__init__(entry, key)
        self._path = path
        self._attr_translation_key = key
        self._attr_options = list(options)

    @property
    def current_option(self) -> str | None:
        """The setting; unknown for a value without a name here."""
        now = self.data.settings.get(self._path)
        return now if now in self._attr_options else None

    async def async_select_option(self, option: str) -> None:
        """Change it."""
        await self.send(f"SET {self._path} {option}")


class Pattern(KestrelEntity, SelectEntity):
    """A test pattern instead of the picture."""

    _attr_translation_key = "pattern"
    _attr_options = list(PATTERNS)
    _attr_entity_category = EntityCategory.DIAGNOSTIC

    @property
    def current_option(self) -> str | None:
        """The pattern shown."""
        now = self.data.settings
        shown = now.get("input.pattern") if now.get("input.source") == "patterns" else "off"
        return shown if shown in PATTERNS else None

    async def async_select_option(self, option: str) -> None:
        """Show it, or go back to what was on before."""
        await self.send(f"PATTERN {option}")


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
