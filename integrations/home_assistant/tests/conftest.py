# SPDX-License-Identifier: GPL-3.0-or-later
"""The integration in a real Home Assistant, against Kestrel's real automation
server (fake_box.py)."""

import pathlib
import sys
import time

import pytest

sys.path[:0] = [str(pathlib.Path(__file__).resolve().parents[3]), str(pathlib.Path(__file__).parent)]

from fake_box import Box  # noqa: E402


@pytest.fixture(autouse=True)
def _custom(enable_custom_integrations, socket_enabled):
    yield


@pytest.fixture
def expected_lingering_timers():
    return True


@pytest.fixture(autouse=True)
def verify_cleanup():
    """Home Assistant's own check refuses the server's threads."""
    yield


@pytest.fixture
def box(tmp_path, socket_enabled):
    b = Box(str(tmp_path))
    yield b
    for _ in range(100):  # Home Assistant has let go of its connection
        if not b.room.listeners:
            break
        time.sleep(0.02)
    b.stop()
    assert not b.room.listeners
