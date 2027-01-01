# SPDX-License-Identifier: GPL-3.0-or-later
"""Kestrel video processor for Home Assistant."""

from __future__ import annotations

import voluptuous as vol

from homeassistant.config_entries import ConfigEntry, ConfigEntryState
from homeassistant.const import CONF_HOST, CONF_PASSWORD, CONF_PORT, Platform
from homeassistant.core import HomeAssistant, ServiceCall, ServiceResponse, SupportsResponse
from homeassistant.exceptions import (
    ConfigEntryAuthFailed,
    ConfigEntryNotReady,
    HomeAssistantError,
    ServiceValidationError,
)
from homeassistant.helpers import config_validation as cv
from homeassistant.helpers.dispatcher import async_dispatcher_send
from homeassistant.helpers.typing import ConfigType

from .client import CannotConnect, InvalidAuth, KestrelClient, KestrelError
from .const import DOMAIN

PLATFORMS = [
    Platform.BINARY_SENSOR,
    Platform.BUTTON,
    Platform.MEDIA_PLAYER,
    Platform.NUMBER,
    Platform.REMOTE,
    Platform.SELECT,
    Platform.SENSOR,
    Platform.SWITCH,
]
CONFIG_SCHEMA = cv.config_entry_only_config_schema(DOMAIN)

type KestrelConfigEntry = ConfigEntry[KestrelClient]


def update_signal(entry: ConfigEntry) -> str:
    """Dispatcher signal: this box's state changed."""
    return f"{DOMAIN}_{entry.entry_id}"


async def async_setup(hass: HomeAssistant, config: ConfigType) -> bool:
    """Register the action for everything that has no entity."""

    async def send(call: ServiceCall) -> ServiceResponse:
        entry = hass.config_entries.async_get_entry(call.data["config_entry_id"])
        if entry is None or entry.domain != DOMAIN or entry.state is not ConfigEntryState.LOADED:
            raise ServiceValidationError("Choose a Kestrel that is set up and loaded")
        client: KestrelClient = entry.runtime_data
        try:
            reply = await client.command(call.data["command"])
        except (KestrelError, CannotConnect, InvalidAuth) as err:
            raise HomeAssistantError(f"Kestrel: {err}") from err
        client.refresh_soon()
        return {"reply": reply} if call.return_response else None

    hass.services.async_register(
        DOMAIN,
        "send_command",
        send,
        schema=vol.Schema(
            {vol.Required("config_entry_id"): cv.string, vol.Required("command"): cv.string}
        ),
        supports_response=SupportsResponse.OPTIONAL,
    )
    return True


async def async_setup_entry(hass: HomeAssistant, entry: KestrelConfigEntry) -> bool:
    """Connect to one box."""
    client = KestrelClient(
        entry.data[CONF_HOST], entry.data[CONF_PORT], entry.data.get(CONF_PASSWORD, "")
    )
    try:
        await client.connect()
    except InvalidAuth as err:
        raise ConfigEntryAuthFailed(str(err)) from err
    except (CannotConnect, KestrelError) as err:
        raise ConfigEntryNotReady(str(err)) from err
    client.on_update = lambda: async_dispatcher_send(hass, update_signal(entry))
    client.on_auth_failed = lambda: entry.async_start_reauth(hass)
    entry.runtime_data = client
    entry.async_on_unload(client.stop)
    await hass.config_entries.async_forward_entry_setups(entry, PLATFORMS)
    client.start()
    return True


async def async_unload_entry(hass: HomeAssistant, entry: KestrelConfigEntry) -> bool:
    """Disconnect."""
    return await hass.config_entries.async_unload_platforms(entry, PLATFORMS)
