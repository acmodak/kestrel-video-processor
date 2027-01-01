# SPDX-License-Identifier: GPL-3.0-or-later
"""Settings that are a number. Live until saved."""

from __future__ import annotations

from dataclasses import dataclass

from homeassistant.components.number import NumberEntity, NumberEntityDescription, NumberMode
from homeassistant.const import PERCENTAGE, EntityCategory, UnitOfTime
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry
from .entity import KestrelEntity

PARALLEL_UPDATES = 0


@dataclass(frozen=True, kw_only=True)
class KestrelNumber(NumberEntityDescription):
    """A number and its setting."""

    path: str
    scale: float = 1  # shown = setting * scale


CONFIG = EntityCategory.CONFIG


def _look(key: str) -> KestrelNumber:
    return KestrelNumber(
        key=key, path=f"look.{key}", entity_category=CONFIG,
        native_min_value=-1, native_max_value=1, native_step=0.05,
    )


def _mask(edge: str) -> KestrelNumber:
    return KestrelNumber(
        key=f"mask_{edge}", path=f"aspect.mask_{edge}", scale=100, entity_category=CONFIG,
        native_min_value=0, native_max_value=45, native_step=0.1,
        native_unit_of_measurement=PERCENTAGE, entity_registry_enabled_default=False,
    )


NUMBERS = (
    KestrelNumber(
        key="brightness", path="tonemap.brightness",
        native_min_value=-2, native_max_value=2, native_step=0.05,
    ),
    _look("saturation"),
    _look("contrast"),
    _look("shadows"),
    KestrelNumber(
        key="motion_strength", path="interp.strength", scale=100, entity_category=CONFIG,
        native_min_value=0, native_max_value=100, native_step=1,
        native_unit_of_measurement=PERCENTAGE,
    ),
    KestrelNumber(
        key="sound_delay", path="audio.delay_ms", entity_category=CONFIG,
        native_min_value=-500, native_max_value=500, native_step=1,
        native_unit_of_measurement=UnitOfTime.MILLISECONDS,
    ),
    *(_mask(edge) for edge in ("top", "bottom", "left", "right")),
)


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entities."""
    add(Number(entry, d) for d in NUMBERS)


class Number(KestrelEntity, NumberEntity):
    """One setting."""

    entity_description: KestrelNumber
    _attr_mode = NumberMode.SLIDER

    def __init__(self, entry: KestrelConfigEntry, description: KestrelNumber) -> None:
        super().__init__(entry, description.key)
        self.entity_description = description
        self._attr_translation_key = description.key

    @property
    def native_value(self) -> float | None:
        """The setting."""
        d = self.entity_description
        value = self.data.settings.get(d.path)
        return None if value is None else round(value * d.scale, 2)

    async def async_set_native_value(self, value: float) -> None:
        """Change it."""
        d = self.entity_description
        await self.send(f"SET {d.path} {round(value / d.scale, 4):g}")
