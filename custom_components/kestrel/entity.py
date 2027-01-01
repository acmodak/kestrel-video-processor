# SPDX-License-Identifier: GPL-3.0-or-later
"""What all Kestrel entities share."""

from __future__ import annotations

from homeassistant.const import CONF_HOST
from homeassistant.exceptions import HomeAssistantError
from homeassistant.helpers.device_registry import DeviceInfo
from homeassistant.helpers.dispatcher import async_dispatcher_connect
from homeassistant.helpers.entity import Entity

from . import KestrelConfigEntry, update_signal
from .client import CannotConnect, InvalidAuth, KestrelError, State
from .const import DOMAIN


class KestrelEntity(Entity):
    """One entity of the box."""

    _attr_has_entity_name = True
    _attr_should_poll = False

    def __init__(self, entry: KestrelConfigEntry, key: str) -> None:
        self._entry = entry
        self.client = entry.runtime_data
        self._attr_unique_id = f"{entry.entry_id}_{key}"
        host = entry.data[CONF_HOST]
        self._attr_device_info = DeviceInfo(
            identifiers={(DOMAIN, entry.entry_id)},
            name="Kestrel",
            manufacturer="Kestrel",
            model="Video processor",
            sw_version=self.client.state.version or None,
            configuration_url=f"http://[{host}]:8080" if ":" in host else f"http://{host}:8080",
        )

    @property
    def data(self) -> State:
        """What the box last said."""
        return self.client.state

    @property
    def available(self) -> bool:
        """Connected, and the picture engine answers."""
        return self.client.connected and self.data.engine

    async def async_added_to_hass(self) -> None:
        """Follow the box."""
        self.async_on_remove(
            async_dispatcher_connect(
                self.hass, update_signal(self._entry), self.async_write_ha_state
            )
        )

    async def send(self, command: str, refresh: bool = True) -> None:
        """Send one command; what goes wrong is shown to the user."""
        try:
            await self.client.command(command)
        except (KestrelError, CannotConnect, InvalidAuth) as err:
            raise HomeAssistantError(f"Kestrel: {err}") from err
        if refresh:
            self.client.refresh_soon()
