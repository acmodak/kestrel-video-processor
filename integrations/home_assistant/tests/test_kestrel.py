# SPDX-License-Identifier: GPL-3.0-or-later
"""Set-up, states, commands and what happens when things go away."""

import asyncio
import json
import pathlib

from homeassistant.config_entries import ConfigEntryState
from homeassistant.exceptions import HomeAssistantError, ServiceValidationError
from homeassistant.helpers import entity_registry as er
from homeassistant.util import dt as dt_util
import pytest
from pytest_homeassistant_custom_component.common import MockConfigEntry

from custom_components.kestrel import client as kc

DIR = pathlib.Path(kc.__file__).parent
PLAYER = "media_player.kestrel"


async def until(hass, test, seconds=5):
    for _ in range(int(seconds * 50)):
        await hass.async_block_till_done()
        if test():
            return
        await asyncio.sleep(0.02)
    raise AssertionError("did not happen")


def state(hass, entity):
    return hass.states.get(entity).state


@pytest.fixture
async def entry(hass, box):
    e = MockConfigEntry(domain="kestrel", title="Kestrel",
                        data={"host": "127.0.0.1", "port": box.port})
    e.add_to_hass(hass)
    assert await hass.config_entries.async_setup(e.entry_id)
    await hass.async_block_till_done()
    yield e
    if e.state is ConfigEntryState.LOADED:
        await hass.config_entries.async_unload(e.entry_id)


async def call(hass, domain, service, **data):
    return await hass.services.async_call(domain, service, data, blocking=True)


async def test_states(hass, box, entry):
    p = hass.states.get(PLAYER)
    assert p.state == "playing"
    a = p.attributes
    assert (a["media_title"], a["media_duration"], a["media_position"]) == ("Some Film", 7200, 61)
    assert (a["source"], a["source_list"]) == ("Kodi", ["Kodi", "Apple TV"])
    assert state(hass, "sensor.kestrel_content") == "hdr"
    assert state(hass, "sensor.kestrel_film_shape") == "wide"
    assert state(hass, "sensor.kestrel_film_ratio") == "2.39"
    assert state(hass, "sensor.kestrel_source_resolution") == "3840x2160"
    assert state(hass, "sensor.kestrel_source_frame_rate") == "23.976"
    assert state(hass, "binary_sensor.kestrel_game_mode") == "off"
    assert state(hass, "select.kestrel_shape_lock") == "auto"
    assert hass.states.get("select.kestrel_load_profile").attributes["options"] == ["Bright room", "Film"]
    # Lens memories are there, but off until wanted.
    assert er.async_get(hass).async_get("button.kestrel_lens_memory_1").disabled


async def test_events_arrive_at_once(hass, box, entry):
    box.engine.status["playback"]["state"] = "paused"
    box.engine.status["source"]["hdr"] = False
    box.observe()
    await until(hass, lambda: state(hass, PLAYER) == "paused", 2)
    await until(hass, lambda: state(hass, "sensor.kestrel_content") == "sdr", 2)
    # Stopped: back to black.
    box.engine.status["playback"] = {"state": "idle", "path": ""}
    box.engine.settings["input"]["source"] = "idle"
    box.observe()
    await until(hass, lambda: state(hass, PLAYER) == "idle", 2)
    assert "media_title" not in hass.states.get(PLAYER).attributes
    await until(hass, lambda: state(hass, "sensor.kestrel_content") == "unknown", 2)


async def test_commands(hass, box, entry):
    await call(hass, "media_player", "media_pause", entity_id=PLAYER)
    assert ("pause", {"on": True}) in box.engine.calls
    await call(hass, "media_player", "media_seek", entity_id=PLAYER, seek_position=600)
    assert ("seek", {"to": 600.0}) in box.engine.calls
    await call(hass, "media_player", "select_source", entity_id=PLAYER, source="Apple TV")
    await until(hass, lambda: hass.states.get(PLAYER).attributes["source"] == "Apple TV")
    await call(hass, "media_player", "media_stop", entity_id=PLAYER)
    assert ("home", {}) in box.engine.calls

    await call(hass, "switch", "turn_on", entity_id="switch.kestrel_smooth_motion")
    await until(hass, lambda: state(hass, "switch.kestrel_smooth_motion") == "on")
    await call(hass, "number", "set_value", entity_id="number.kestrel_tone_mapping_brightness", value=-0.25)
    await until(hass, lambda: state(hass, "number.kestrel_tone_mapping_brightness") == "-0.25")
    await call(hass, "select", "select_option", entity_id="select.kestrel_load_profile", option="Film")
    await until(hass, lambda: state(hass, "number.kestrel_tone_mapping_brightness") == "0.4")
    await call(hass, "select", "select_option", entity_id="select.kestrel_shape_lock", option="2.39")
    await until(hass, lambda: state(hass, "select.kestrel_shape_lock") == "2.39")
    await call(hass, "select", "select_option", entity_id="select.kestrel_shape_lock", option="auto")
    await until(hass, lambda: state(hass, "select.kestrel_shape_lock") == "auto")
    await call(hass, "button", "press", entity_id="button.kestrel_save_settings")
    assert ("save", {}) in box.engine.calls

    await call(hass, "remote", "send_command", entity_id="remote.kestrel_remote",
               command=["menu", "down", "ok"], delay_secs=0)
    keys = [kw["name"] for cmd, kw in box.engine.calls if cmd == "key"]
    assert keys == ["menu", "down", "ok"]
    with pytest.raises(ServiceValidationError):
        await call(hass, "remote", "send_command", entity_id="remote.kestrel_remote", command=["volume_up"])


async def test_signal_details(hass, box, entry):
    for entity, value in {
        "sensor.kestrel_output_resolution": "3840x2160", "sensor.kestrel_output_rate": "59.94",
        "sensor.kestrel_output_format": "hdr10", "sensor.kestrel_hdr_maxcll": "1200.0",
        "sensor.kestrel_picture_delay": "84.0", "binary_sensor.kestrel_hdmi_signal": "unknown",
        "binary_sensor.kestrel_unsaved_changes": "off",
    }.items():
        assert state(hass, entity) == value, entity
    ends = hass.states.get("sensor.kestrel_film_ends").state
    left = (dt_util.parse_datetime(ends) - dt_util.utcnow()).total_seconds()
    assert 7130 < left < 7145
    box.engine.status["source"]["signal"] = "none"
    box.engine.settings["interp"]["enabled"] = True  # in the web UI
    box.observe()
    await until(hass, lambda: state(hass, "binary_sensor.kestrel_hdmi_signal") == "off", 2)
    await until(hass, lambda: state(hass, "switch.kestrel_smooth_motion") == "on", 2)


async def test_messages(hass, box, entry):
    def last():
        return [kw for cmd, kw in box.engine.calls if cmd == "message"][-1]
    await call(hass, "notify", "send_message", entity_id="notify.kestrel_on_screen_message",
               title="Front door", message="Somebody\nis there")
    assert last() == {"seconds": 8.0, "text": "Front door\nSomebody is there"}
    await call(hass, "kestrel", "show_message", config_entry_id=entry.entry_id, message="Volume 45",
               level=45, color=[255, 128, 0], position="top", seconds=2)
    assert last() == {"seconds": 2.0, "text": "Volume 45", "level": 0.45, "color": "FF8000",
                      "top": True, "opacity": 0.88}
    await call(hass, "kestrel", "show_message", config_entry_id=entry.entry_id, message="")
    assert last()["text"] == ""


async def test_every_setting(hass, box, entry):
    """Each entity reads and writes a setting Kestrel has, with values it takes."""
    from custom_components.kestrel import number, select, switch
    schema = json.loads((DIR.parents[1] / "demo/data/schema.json").read_text())
    for d in number.NUMBERS:
        spec = schema[d.path]
        assert spec["min"] <= d.native_min_value / d.scale + 1e-6, d.key
        assert d.native_max_value / d.scale <= spec["max"] + 1e-6, d.key
    for path, options in select.CHOICES.values():
        assert set(options) <= set(schema[path]["options"]), path
    assert set(select.PATTERNS) - {"off"} == set(schema["input.pattern"]["options"])
    for path in switch.SWITCHES.values():
        assert schema[path]["type"] == "bool"
    await call(hass, "number", "set_value", entity_id="number.kestrel_smooth_motion_strength", value=45)
    await until(hass, lambda: state(hass, "number.kestrel_smooth_motion_strength") == "45.0")
    assert box.engine.settings["interp"]["strength"] == 0.45
    await call(hass, "select", "select_option", entity_id="select.kestrel_fill_the_screen", option="nls")
    await until(hass, lambda: state(hass, "select.kestrel_fill_the_screen") == "nls")
    await call(hass, "switch", "turn_off", entity_id="switch.kestrel_tone_mapping")
    await until(hass, lambda: state(hass, "switch.kestrel_tone_mapping") == "off")
    await call(hass, "select", "select_option", entity_id="select.kestrel_test_pattern", option="framing")
    await until(hass, lambda: state(hass, "select.kestrel_test_pattern") == "framing")
    await call(hass, "select", "select_option", entity_id="select.kestrel_test_pattern", option="off")
    await until(hass, lambda: state(hass, "select.kestrel_test_pattern") == "off")
    await call(hass, "button", "press", entity_id="button.kestrel_undo_unsaved_changes")
    assert ("revert", {}) in box.engine.calls


async def test_hdmi_source_has_no_transport(hass, box, entry):
    box.engine.status["playback"]["path"] = ""
    box.engine.settings["input"]["source"] = "decklink"
    box.observe()
    await until(hass, lambda: state(hass, "sensor.kestrel_input_type") == "decklink")
    from homeassistant.components.media_player import MediaPlayerEntityFeature as F
    assert hass.states.get(PLAYER).attributes["supported_features"] == F.SELECT_SOURCE


async def test_send_command_action(hass, box, entry):
    async def send(line):
        return await hass.services.async_call(
            "kestrel", "send_command", {"config_entry_id": entry.entry_id, "command": line},
            blocking=True, return_response=True)
    assert await send("PICTUREMODE 0C") == {"reply": ""}
    assert await send("GET tonemap.brightness") == {"reply": "0.0"}
    with pytest.raises(HomeAssistantError, match="unknown command"):
        await send("FLY")
    with pytest.raises(HomeAssistantError, match="one command"):
        await send("HELLO\nSAVE")


async def test_engine_restart_and_server_restart(hass, box, entry, monkeypatch):
    monkeypatch.setattr(kc, "RETRY", (0.1,))
    c = entry.runtime_data
    box.engine.down = True
    c.refresh_soon()
    await until(hass, lambda: state(hass, PLAYER) == "unavailable")
    assert c.connected  # the connection itself stays
    box.engine.down = False
    c.refresh_soon()
    await until(hass, lambda: state(hass, PLAYER) == "playing")
    # The whole web UI service restarts: connections are cut.
    box.stop()
    c._writer.close()
    await until(hass, lambda: state(hass, PLAYER) == "unavailable")
    await asyncio.sleep(0.3)
    box.start()
    await until(hass, lambda: state(hass, PLAYER) == "playing")


async def test_set_up_with_password(hass, box):
    await hass.async_add_executor_job(box.auth.set_password, "right-one")
    flows = hass.config_entries.flow
    r = await flows.async_init("kestrel", context={"source": "user"})
    data = {"host": " 127.0.0.1 ", "port": box.port}
    r = await flows.async_configure(r["flow_id"], dict(data))
    assert r["errors"] == {"base": "invalid_auth"}
    r = await flows.async_configure(r["flow_id"], data | {"password": "wrong-one"})
    assert r["errors"] == {"base": "invalid_auth"}
    r = await flows.async_configure(r["flow_id"], data | {"password": "right-one"})
    assert r["type"] == "create_entry" and r["data"]["host"] == "127.0.0.1"
    await hass.async_block_till_done()
    entry = r["result"]
    assert entry.state is ConfigEntryState.LOADED
    # Twice is refused.
    r = await flows.async_init("kestrel", context={"source": "user"})
    r = await flows.async_configure(r["flow_id"], data | {"password": "right-one"})
    assert r["reason"] == "already_configured"
    # A new password on the box: Home Assistant asks for it, once.
    await hass.async_add_executor_job(box.auth.set_password, "newer-one")
    entry.runtime_data.refresh_soon()
    await until(hass, lambda: flows.async_progress_by_handler("kestrel"))
    flow = flows.async_progress_by_handler("kestrel")[0]
    r = await flows.async_configure(flow["flow_id"], {"password": "newer-one"})
    assert r["reason"] == "reauth_successful"
    await hass.async_block_till_done()
    assert entry.state is ConfigEntryState.LOADED
    await hass.config_entries.async_unload(entry.entry_id)


async def test_wrong_port(hass, box):
    flows = hass.config_entries.flow
    r = await flows.async_init("kestrel", context={"source": "user"})
    r = await flows.async_configure(r["flow_id"], {"host": "127.0.0.1", "port": 1})
    assert r["errors"] == {"base": "cannot_connect"}


def test_texts():
    strings = json.loads((DIR / "strings.json").read_text())
    assert strings == json.loads((DIR / "translations/en.json").read_text())
    icons = json.loads((DIR / "icons.json").read_text())["entity"]
    for platform, keys in icons.items():
        assert set(keys) <= set(strings["entity"][platform])
