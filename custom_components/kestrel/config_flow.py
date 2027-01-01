# SPDX-License-Identifier: GPL-3.0-or-later
"""Set up a Kestrel box from the user interface."""

from __future__ import annotations

from collections.abc import Mapping
import logging
from typing import Any

import voluptuous as vol

from homeassistant.config_entries import ConfigFlow, ConfigFlowResult
from homeassistant.const import CONF_HOST, CONF_PASSWORD, CONF_PORT
from homeassistant.helpers.selector import TextSelector, TextSelectorConfig, TextSelectorType

from .client import CannotConnect, InvalidAuth, KestrelClient, KestrelError
from .const import DEFAULT_PORT, DOMAIN

_LOGGER = logging.getLogger(__name__)
PASSWORD = TextSelector(TextSelectorConfig(type=TextSelectorType.PASSWORD))
SCHEMA = vol.Schema(
    {
        vol.Required(CONF_HOST): str,
        vol.Required(CONF_PORT, default=DEFAULT_PORT): vol.All(int, vol.Range(1, 65535)),
        vol.Optional(CONF_PASSWORD): PASSWORD,
    }
)


async def _check(data: Mapping[str, Any]) -> dict[str, str]:
    """Try the connection; returns the form's errors."""
    client = KestrelClient(data[CONF_HOST], data[CONF_PORT], data.get(CONF_PASSWORD, ""))
    try:
        await client.connect()
    except InvalidAuth:
        return {"base": "invalid_auth"}
    except (CannotConnect, KestrelError) as err:
        _LOGGER.debug("Cannot connect: %s", err)
        return {"base": "cannot_connect"}
    finally:
        await client.stop()
    return {}


class KestrelConfigFlow(ConfigFlow, domain=DOMAIN):
    """Ask for the address, and the password if one is set."""

    VERSION = 1

    async def async_step_user(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        """First set-up."""
        errors: dict[str, str] = {}
        if user_input is not None:
            user_input[CONF_HOST] = user_input[CONF_HOST].strip()
            self._async_abort_entries_match(
                {CONF_HOST: user_input[CONF_HOST], CONF_PORT: user_input[CONF_PORT]}
            )
            if not (errors := await _check(user_input)):
                return self.async_create_entry(title="Kestrel", data=user_input)
        return self.async_show_form(
            step_id="user",
            data_schema=self.add_suggested_values_to_schema(SCHEMA, user_input),
            errors=errors,
        )

    async def async_step_reconfigure(
        self, user_input: dict[str, Any] | None = None
    ) -> ConfigFlowResult:
        """The box moved to another address."""
        entry = self._get_reconfigure_entry()
        errors: dict[str, str] = {}
        if user_input is not None:
            user_input[CONF_HOST] = user_input[CONF_HOST].strip()
            if not (errors := await _check(user_input)):
                return self.async_update_reload_and_abort(entry, data=user_input)
        known = {k: v for k, v in entry.data.items() if k != CONF_PASSWORD}
        return self.async_show_form(
            step_id="reconfigure",
            data_schema=self.add_suggested_values_to_schema(SCHEMA, user_input or known),
            errors=errors,
        )

    async def async_step_reauth(self, entry_data: Mapping[str, Any]) -> ConfigFlowResult:
        """The password was set or changed on the box."""
        return await self.async_step_reauth_confirm()

    async def async_step_reauth_confirm(
        self, user_input: dict[str, Any] | None = None
    ) -> ConfigFlowResult:
        """Ask for the new password."""
        entry = self._get_reauth_entry()
        errors: dict[str, str] = {}
        if user_input is not None:
            data = {**entry.data, **user_input}
            if not (errors := await _check(data)):
                return self.async_update_reload_and_abort(entry, data=data)
        return self.async_show_form(
            step_id="reauth_confirm",
            data_schema=vol.Schema({vol.Required(CONF_PASSWORD): PASSWORD}),
            errors=errors,
        )
