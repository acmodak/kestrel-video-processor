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
| `notify.kestrel_on_screen_message` | Shows a message on the picture; a title becomes the first line |
| Content, Film shape, Film ratio | HDR or SDR; narrow, medium or scope; 2.39 |
| Film ends | The time the film will be over, for lights before the credits |
| Playback, Input type, Source resolution, Source frame rate | What Kestrel is showing |
| HDMI signal, Detected ratio, HDR mastering peak, MaxCLL, MaxFALL | More about the source |
| Output resolution, Output rate, Output format, Picture delay | What goes to the display |
| Game mode, Unsaved changes | On or off |
| Smooth motion and its strength, Tone mapping, its curve and brightness, Saturation, Contrast, Shadows, AI upscaling, Smooth banding | Picture settings |
| Shape lock, Fill the screen, Lens memories follow, Mask top / bottom / left / right | Shape. The masks are turned off at first |
| Game mode (choice), Subtitles, Film sound delay, Compare, Test pattern | Choose one |
| Load profile | Shows no current choice: Kestrel does not keep track of the last one loaded |
| Save settings, Undo unsaved changes | Keep the settings as they are now, or go back |
| Lens memory 1 to 5 | Turned off at first; enable the ones you use |

Settings changed in the web UI show up within 30 seconds; smooth motion, tone
mapping brightness, shape lock and everything about the picture at once.

For anything else there is the action `kestrel.send_command`, which sends one
line of the protocol and can return the answer.

The action `kestrel.show_message` shows a message with a color, a position, a
time and a level bar:

```yaml
action: kestrel.show_message
data:
  config_entry_id: YOUR_KESTREL_ID
  title: Front door
  message: Somebody is there
  seconds: 10
  position: top
  color: [255, 144, 64]
```

In the automation editor choose the box from the list instead of writing its id.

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
4. Connections, Control & Audio Video: see the wiring below.

**Wiring.** The driver has two parts. *Kestrel* is the player (films, the
remote). *Kestrel HDMI Inputs* is the switch in front of it, with eight inputs:

- each source: its HDMI output to **HDMI In 1** to **8**;
- Kestrel's own player: **Player Out** to the HDMI In that stands for Kodi;
- **Kestrel HDMI Out** to the projector or display;
- the **Audio** connections likewise, if sound takes the same way.

Control4 then chooses the input by itself when somebody picks a source. HDMI In
1 means the first input on Kestrel's Input page, and so on; the properties *HDMI
In 1* to *8* let you choose another by name. (*Kestrel Inputs* lists them. A
name with a comma in it cannot be chosen there.)

**On the remote:** arrows, OK, Back, Menu and Info are Kestrel's keys (they go to
Kodi while its menus show). Guide opens Kestrel's own menu, also over Kodi. Skip
jumps 30 seconds, scan 10. Turning the room off stops a film.

**On the picture:** set *Show Room Volume* and *Show Room Mute* to On and the
room's volume and mute show on the screen, with no programming. Messages
(doorbell, alarm) come from the *Show* commands, or by writing to the variables
`QUICK_MESSAGE`, `MESSAGE1` and `MESSAGE2` (two lines) and `VOLUME_DISPLAY`.
Color, position, time and background are properties.

**Programming**

- *Events:* playing, paused, stopped, ended, film nearly over (5 minutes before
  the end, adjustable); HDR, SDR; each film shape and each usual ratio (1.33,
  1.66, 1.78, 1.85, 2.00, 2.20, 2.35 to 2.40, 2.76); input; signal found and
  lost; source and output format; game mode; connection.
- *Variables:* the same, and source and output resolution and rate, HDR
  mastering peak, MaxCLL and MaxFALL, detected ratio, picture delay, minutes
  left, tone mapping brightness, smooth motion, unsaved changes.
  `FILM_RATIO_X100` is the ratio as a number (239), to compare with.
- *Commands:* inputs and profiles by name; keys, play, pause, stop, jump;
  messages; shape lock, how the screen is filled, screen shape, masking of each
  edge, anamorphic lens, lens memories; tone mapping, its curve and brightness,
  saturation, contrast, shadows, smooth motion, AI upscaling, banding, game mode;
  subtitles, sound delay; compare, test patterns; projector picture mode; save
  and undo. *Change Setting* reaches every other setting, *Send Command* every
  other line of the protocol; the answer shows on the Lua tab.

Programming runs only when a value changes. A restarted controller does not move
the masking in the middle of a film.

**Sources behind a receiver:** when the receiver sends every source down one
HDMI cable, Kestrel cannot tell them apart. Let Control4 say so: when the room's
source becomes Apple TV, run *Select the Kestrel input Apple TV*.

Masking: with fixed positions, one event per ratio (*When Kestrel gets a 1.85
picture*); with free positions, *another shape or ratio* and the variable
`FILM_RATIO_X100`. A ratio counts once it has lasted two seconds (Room page).

Kestrel has no standby, so there are no power commands: switch the projector, not
the box.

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
