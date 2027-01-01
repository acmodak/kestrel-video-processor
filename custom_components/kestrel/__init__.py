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
    Platform.NOTIFY,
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


def message_text(message: str, title: str | None) -> str:
    """Two lines at most, as Kestrel takes them."""
    lines = [" ".join(t.split()) for t in (title or "", *message.split("\n", 1))]
    lines = [t for t in lines if t]
    return "\\n".join([lines[0], " ".join(lines[1:])]) if len(lines) > 1 else "".join(lines)


async def async_setup(hass: HomeAssistant, config: ConfigType) -> bool:
    """Register the action for everything that has no entity."""

    async def ask(call: ServiceCall, command: str) -> str:
        entry = hass.config_entries.async_get_entry(call.data["config_entry_id"])
        if entry is None or entry.domain != DOMAIN or entry.state is not ConfigEntryState.LOADED:
            raise ServiceValidationError("Choose a Kestrel that is set up and loaded")
        client: KestrelClient = entry.runtime_data
        try:
            reply = await client.command(command)
        except (KestrelError, CannotConnect, InvalidAuth) as err:
            raise HomeAssistantError(f"Kestrel: {err}") from err
        client.refresh_soon()
        return reply

    async def send(call: ServiceCall) -> ServiceResponse:
        reply = await ask(call, call.data["command"])
        return {"reply": reply} if call.return_response else None

    async def show(call: ServiceCall) -> None:
        d = call.data
        text = message_text(d["message"], d.get("title"))
        options = f"seconds={d['seconds']} at={d['position']} opacity={d['background']}"
        if "color" in d:
            options += " color=" + "".join(f"{c:02X}" for c in d["color"])
        if "level" in d:
            options += f" level={d['level']}"
        await ask(call, f"MESSAGE {options} {text}")

    hass.services.async_register(
        DOMAIN,
        "send_command",
        send,
        schema=vol.Schema(
            {vol.Required("config_entry_id"): cv.string, vol.Required("command"): cv.string}
        ),
        supports_response=SupportsResponse.OPTIONAL,
    )
    percent = vol.All(vol.Coerce(int), vol.Range(0, 100))
    hass.services.async_register(
        DOMAIN,
        "show_message",
        show,
        schema=vol.Schema(
            {
                vol.Required("config_entry_id"): cv.string,
                vol.Required("message"): cv.string,
                vol.Optional("title"): cv.string,
                vol.Optional("seconds", default=5): vol.All(vol.Coerce(int), vol.Range(1, 3600)),
                vol.Optional("position", default="bottom"): vol.In(["bottom", "top"]),
                vol.Optional("background", default=88): percent,
                vol.Optional("color"): vol.All(
                    vol.ExactSequence([vol.All(vol.Coerce(int), vol.Range(0, 255))] * 3)
                ),
                vol.Optional("level"): percent,
            }
        ),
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
