# SPDX-License-Identifier: GPL-3.0-or-later
"""Messages on the picture: a doorbell, the end of the washing."""

from __future__ import annotations

from homeassistant.components.notify import NotifyEntity, NotifyEntityFeature
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from . import KestrelConfigEntry, message_text
from .entity import KestrelEntity

PARALLEL_UPDATES = 1


async def async_setup_entry(
    hass: HomeAssistant, entry: KestrelConfigEntry, add: AddConfigEntryEntitiesCallback
) -> None:
    """Add the entity."""
    add([OnScreen(entry, "message")])


class OnScreen(KestrelEntity, NotifyEntity):
    """Shows a message for eight seconds; kestrel.show_message has the options."""

    _attr_translation_key = "message"
    _attr_supported_features = NotifyEntityFeature.TITLE

    async def async_send_message(self, message: str, title: str | None = None) -> None:
        """Show it."""
        await self.send(f"MESSAGE seconds=8 {message_text(message, title)}", refresh=False)
