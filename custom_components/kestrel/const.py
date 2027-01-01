# SPDX-License-Identifier: GPL-3.0-or-later
"""Constants for the Kestrel integration."""

DOMAIN = "kestrel"
DEFAULT_PORT = 44077

# The box's remote keys (docs/automation.md, KEY).
KEYS = ("menu", "info", "up", "down", "left", "right", "ok", "back", "osd")

# Choices for locking the picture's shape.
LOCK_MODES = ("auto", "hold", "widen")
LOCK_RATIOS = ("1.33", "1.78", "1.85", "2.00", "2.20", "2.35", "2.39", "2.40")
LENS_MEMORIES = 5
PATTERNS = (
    "off", "black_clipping", "white_clipping", "grey_steps", "grey_ramp", "colour_bars",
    "colour_saturation", "sharpness", "framing", "window", "full_field", "hdr_highlights",
)
