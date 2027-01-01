# Control4 and Home Assistant

Both integrations talk to Kestrel's automation server
([automation.md](automation.md)) over the local network and keep one connection
open, so changes show up at once. Nothing is installed on the Kestrel box.

Before either one:

1. Give the box a fixed address (a DHCP reservation in the router).
2. Web UI, Room page: **Accept control connections** is on (the default), port 44077.
3. If a password is set on the Security page, have it ready.

The protocol is not encrypted, the password included: keep Kestrel and the
controller on a network you trust.

**Play, pause, stop and seek** work for films Kestrel plays itself (from Kodi or
a file). For an HDMI source they do nothing on purpose: Kestrel cannot pause the
player behind it, so control that one at the source. Stopping or pausing only
Kestrel would leave a black or frozen picture.

**Settings** changed from outside are live until saved, as in the web UI.

## Home Assistant

Needs Home Assistant 2025.3 or newer. Two ways to install:

- **HACS:** Custom repositories, add
  `https://github.com/acmodak/kestrel-video-processor` as an *Integration*,
  then download **Kestrel Video Processor**.
- **By hand:** copy `custom_components/kestrel` from this repository into the
  `custom_components` folder next to Home Assistant's `configuration.yaml`.

Restart Home Assistant, then Settings → Devices & services → Add integration →
**Kestrel Video Processor**, and enter the address (and the password if one is
set). If the address changes later, use **Reconfigure** on the integration.

| Entity | What it does |
|---|---|
| `media_player.kestrel` | Playing / paused / idle, film name, position; play, pause, stop, seek; source = Kestrel's virtual inputs |
| `remote.kestrel_remote` | Keys: `menu`, `info`, `up`, `down`, `left`, `right`, `ok`, `back`, `osd` |
| Content, Film shape, Film ratio | HDR or SDR; narrow, medium or scope; 2.39 |
| Playback, Input type, Source resolution, Source frame rate | What Kestrel is showing |
| Game mode | On while it is in effect |
| Smooth motion, Tone mapping brightness | Change the setting |
| Shape lock, Load profile | Choose one. Load profile shows no current choice: Kestrel does not keep track of the last one loaded |
| Save settings | Keep the settings as they are now |
| Lens memory 1 to 5 | Turned off at first; enable the ones you use |

Settings changed in the web UI show up within 30 seconds; everything else at once.

For anything else there is the action `kestrel.send_command`, which sends one
line of the protocol and can return the answer.

Dim the lights with the film:

```yaml
automation:
  - alias: Cinema lights
    triggers:
      - trigger: state
        entity_id: media_player.kestrel
        to: ["playing", "paused", "idle"]
    actions:
      - action: light.turn_on
        target: { entity_id: light.cinema }
        data:
          brightness_pct: "{{ {'playing': 0, 'paused': 20}.get(trigger.to_state.state, 60) }}"
          transition: 3
```

Masking: use the state of `sensor.kestrel_film_shape` (`wide`, `medium`,
`narrow`). It changes only after a shape has lasted two seconds.

## Control4

The driver is one file, `kestrel.c4z`. Make it with

```sh
python3 integrations/control4/build.py .
```

or download it from a CI run on GitHub (artifact *kestrel-control4*). Adding a driver needs Composer Pro, so
usually the dealer.

1. Composer Pro: Driver → Add or Update Driver or Agent, choose `kestrel.c4z`,
   then add **Kestrel Video Processor** to the cinema.
2. Connections → Network: enter the box's address.
3. Properties: the password, if one is set. **Connection** then says
   *Connected*.
4. Connections: **HDMI Out** to the projector or display; **HDMI Audio Out** to
   the receiver if Kestrel's own sound goes there.

**On the remote:** arrows, OK, Back, Menu and Info are Kestrel's keys (they go to
Kodi while its menus show). Guide opens Kestrel's own menu, also over Kodi. Skip
jumps 30 seconds, scan 10. Turning the room off stops a film.

**Programming:** events for playing, paused, stopped, ended, HDR, SDR, each film
shape, input, game mode and the connection; the same as variables; commands for
inputs and profiles by name, shape lock, smooth motion, tone mapping brightness,
lens memories, projector picture mode and saving. **Send Command** sends any
other line of the protocol; the answer shows on the Lua tab.

**Sources behind a receiver:** when the receiver sends every source down one
HDMI cable, Kestrel cannot tell them apart. Let Control4 say so: when the room's
source becomes Apple TV, run *Select the Kestrel input Apple TV*.

Masking: *When Kestrel gets a scope picture* and *gets a picture up to 1.9 wide*,
or *another shape or ratio* with the variable `FILM_RATIO`.

The port is fixed at 44077 in the driver. To use another, change the number in
both `driver.xml` and `driver.lua` and build it again.

## Tests

```sh
pip install -r integrations/control4/requirements-test.txt
python3 -m unittest discover -s integrations/control4/tests

pip install -r integrations/home_assistant/requirements-test.txt   # Python 3.13
cd integrations/home_assistant && python3 -m pytest
```

Both run against the real automation server with a stand-in for the picture
engine. The Control4 tests use a stand-in for the controller too, so the driver
still has to be tried on a real one.

The Control4 driver is written from scratch. Do not copy code from Control4's
SDK samples into it: their licence claims ownership of what is made from them,
which does not go with the GPL.
