# Room control and automation

Kestrel can tell the rest of the room what is playing, and the rest of the
room can drive Kestrel:

- **Projector picture mode** follows the content: one mode for SDR films and
  sources, another for HDR ones (JVC and Sony, set on the Projector tab).
- **Triggers** send a message to another device when something changes: move
  the screen masking for a scope film, switch the receiver's mode, dim the
  lights on pause (Room tab).
- **The automation server** is a plain text protocol over TCP for control
  systems (Crestron, Savant, RTI) and scripts. For **Control4 and Home
  Assistant** there are ready-made integrations on top of it:
  [integrations.md](integrations.md).

All of this runs in the web UI service (`kestrel-ui`), so that service must
be running. The room set-up is kept in `/var/lib/kestrel/room.json` and is
part of backups.

## Events

Kestrel watches its own state a few times a second. These are the events,
used both by triggers and by the automation server:

| Event | Values | Meaning |
|---|---|---|
| `hdr` | `hdr`, `sdr` | The content (the film or the source), not the signal Kestrel sends out. |
| `aspect` | `narrow`, `medium`, `wide` | The picture's shape, from black-bar detection or the aspect lock: below 1.9 (16:9, 1.85), 1.9 to 2.2 (2.00, 2.20), 2.2 and wider (scope). Only while something plays, and only once a shape has lasted 2 seconds (**Film shape must last** on the Room tab, 0 to 10), so a studio logo or the first frames of a film do not move anything. While a ratio is locked, locking another one of the same kind (1.78 to 1.85) also sends the event, to triggers on any change only: use those for controllers that take `{ratio}`. |
| `playback` | `playing`, `paused`, `ended`, `menu`, `idle` | `menu`: Kodi's menus are shown (input `kodi`), nothing is playing. |
| `input` | `file`, `decklink`, `v4l2`, `kodi`, `patterns`, `testpattern`, `idle` | What Kestrel is showing. |
| `game` | `on`, `off` | Game mode in effect. |

When the web UI service starts, every event fires once with the current
value, so devices are brought in line after a restart.

## Projector picture mode

Projector tab → **Picture mode**: choose a mode for SDR content and one for
HDR content. Kestrel sends it when the content changes between SDR and HDR,
and when you change the choice. **Send now** tries it straight away.

Kestrel tone maps HDR itself and normally sends SDR (BT.709 or BT.2020) or a
tone-mapped HDR10 signal, so the projector's own HDR modes are usually not
what you want for HDR films. A common set-up is two calibrated user modes:
one for SDR (BT.709) and one with the wider gamut for HDR films.

| Projector | Command | Values |
|---|---|---|
| JVC D-ILA | Picture Mode (`21 89 01 'P' 'M' 'P' 'M'` + 2 characters + `0A`, acknowledged `06 89 01 'P' 'M' 0A`) | `00` Film, `01` Cinema, `03` Natural, `04` HDR10, `0B` Frame Adapt HDR, `0C`–`11` User 1–6, `14` HLG. Not every model has every mode. |
| Sony | SDCP item `00 02` (Calib. Preset) | A preset number. The numbering depends on the model (for example 0 Cinema Film 1, 1 Cinema Film 2, …): see the projector's protocol manual. |

The connection (address, port, password) is the one used for lens memories.

## Triggers

Room tab → **Add a trigger**:

- **When**: an event, and either a value ("becomes scope") or any change.
- **Wait first**: 0 to 60 seconds, for devices that need a moment.
- **Send**: a **TCP message** (connect, send, close), a **UDP message**, or an
  **HTTP request** (GET, POST or PUT).

Messages are text with escapes for control characters and raw bytes:
`\r`, `\n`, `\t`, `\\` and `\xHH` (one byte in hex). They can hold the current
values: `{aspect}`, `{ratio}` (e.g. `2.39`), `{hdr}`, `{playback}`, `{input}`,
`{input_name}` (the virtual input in use), `{title}` (the film's file name),
`{game}`, `{width}`, `{height}`, `{fps}`. URLs and HTTP bodies take the same
fields.

**Test** sends a trigger's message now. The list shows when each trigger last
fired and whether it worked.

Examples (the commands are illustrations: use the ones in your device's
control manual):

| Purpose | When | Send |
|---|---|---|
| Masking to scope | Film shape becomes scope | TCP to the masking controller, e.g. `SCOPE\r` |
| Masking to 16:9 | Film shape becomes narrow | TCP, e.g. `FLAT\r` |
| Tell a controller every shape | Film shape changes | HTTP GET `http://controller/kestrel?aspect={aspect}&ratio={ratio}` |
| Lights up on pause | Playback becomes paused | HTTP POST to the lighting system |
| Binary protocol | any | TCP, e.g. `\x02\x10\x01\x03` |

## Automation server

A plain text protocol over TCP, port **44077** by default (Room tab: on/off
and port). One command per line (CR LF or LF); every command gets one reply
line, `OK ...` or `ERROR <reason>`. Commands are not case sensitive. On
connecting, Kestrel sends `OK Kestrel ready`.

| Command | Does | Reply |
|---|---|---|
| `HELLO` | Check the connection | `OK Kestrel 0.1.0` |
| `AUTH <password>` | Sign in, once per connection (only when a password is set) | `OK` or `ERROR wrong password` |
| `STATUS` | Current state | `OK hdr=hdr aspect=wide playback=playing input=file game=off ratio=2.39 width=3840 height=2160 fps=23.976 position=61.0 duration=7200.0` (`-` when not known; position and duration in seconds, more may be added at the end) |
| `KEY <name>` | A remote key: `menu`, `info`, `up`, `down`, `left`, `right`, `ok`, `back`; `osd` opens Kestrel's menu even over Kodi's menus | `OK` |
| `PLAY`, `PAUSE` | Playback | `OK` |
| `STOP` | Stop the film and go back to Kodi's menus or black | `OK`, or `ERROR no film is playing` (an HDMI source is left alone) |
| `SEEK <seconds>` | Jump in the film: `SEEK 600` from the start, `SEEK +30`, `SEEK -30` | `OK 630.0` (the new position), or `ERROR no film is playing` |
| `TITLE` | The film playing, from its file name | `OK Some Film` (`OK -` for none) |
| `PROFILE <name>` | Load a profile | `OK` |
| `INFO` | Signal in, signal out, what is set | `OK signal=locked range=hdr width=3840 height=2160 fps=23.976 mastering_nits=1000 max_cll=1200 max_fall=300 ratio=2.39 detected=2.39 lock=auto out_width=3840 out_height=2160 out_hz=59.940 out_mode=sdr_bt2020 delay_ms=84 brightness=0.00 motion=on game=off position=61 duration=7200 unsaved=no` (`-` when not known; more may be added at the end) |
| `MESSAGE [options] <text>` | Show a message on the picture, see below. `MESSAGE` alone takes it away | `OK` |
| `ADJUST <setting> <step>` | Change a number by a step: `ADJUST tonemap.brightness -0.1` | `OK` and the new value |
| `INPUT NEXT`, `INPUT PREVIOUS` | The next virtual input, round and round | `OK` and its name |
| `PROFILES` | The profiles there are | `OK` and the names, separated by tabs |
| `INPUT <name>` | Choose a virtual input by name or id, e.g. `INPUT Apple TV` (docs/capture.md) | `OK`, or `ERROR` with the names there are |
| `INPUT` | The virtual input in use | `OK Apple TV` (`OK -` for none) |
| `INPUTS` | The virtual inputs there are | `OK` and the names, separated by tabs |
| `ASPECT <ratio>` | Lock the picture's shape, e.g. `ASPECT 2.39` (1 to 3) | `OK ratio 2.39` |
| `ASPECT HOLD`, `WIDEN`, `AUTO` | Lock the shape on the screen now / only ever go wider / follow the film | `OK ratio 1.85`, `OK widen`, `OK auto` |
| `ASPECT` | The lock and the shape shown | `OK auto 2.39` |
| `GET <setting>` | Read a setting, e.g. `GET tonemap.brightness` | `OK 0.5` (JSON) |
| `SET <setting> <value>` | Change a setting live, e.g. `SET tonemap.brightness 0.5`, `SET aspect.mode nls`, `SET interp.enabled true` | `OK <value as applied>` |
| `PATTERN <name>` | Show a set-up pattern (`black_clipping`, `framing`, …) | `OK` |
| `PATTERN OFF` | Back to the input shown before | `OK` |
| `LENS <1-10>` | Recall a lens memory now | `OK` or `ERROR <projector's error>` |
| `PICTUREMODE <code>` | Switch the projector's picture mode now | `OK` |
| `SAVE`, `REVERT` | Keep the current settings / go back to the saved ones | `OK` |
| `HELP` | List the commands | `OK ...` |
| `QUIT` | Close the connection | `OK bye` |

Events are pushed to every connected client as they happen, on their own
line:

```
EVENT hdr hdr
EVENT aspect wide 2.39
EVENT playback paused
EVENT input file
EVENT game off
EVENT input_name Apple TV
EVENT title Some Film
EVENT lock ratio 2.39
EVENT ratio 2.39
EVENT signal locked
EVENT format 3840x2160 23.976
EVENT output 3840x2160 59.940 hdr10
EVENT motion on
EVENT brightness 0.25
```

The last nine are only pushed here, not offered for triggers: `input_name` is
the virtual input (two sources on one HDMI port have the same `input`), `title`
the film's file name, `lock` the shape lock as `ASPECT` reports it, `ratio` the
film's exact ratio once it has lasted (also 1.78 to 1.85, which is the same
`aspect`), `signal` whether the HDMI input finds one (`locked`, `none`),
`format` and `output` the signal in and out. `-` means none. Ignore events you do not know: more may be added.

So a control system can keep one connection open, send commands and react to
events on the same socket. While the
picture engine restarts (an update), commands that need it answer `ERROR engine
not reachable ...` and the connection stays. A client that takes no data for
two seconds, or does not answer on the network for about a minute, is dropped.
Settings names are the ones in the config file and
the REST API (`docs/ui.md`, "Geometry settings in JSON" and `GET /api/schema`).

Try it from a terminal:

```sh
nc box 44077
HELLO
STATUS
SET tonemap.brightness 0.3
```

When a password is set on the Security tab of the web UI, send
`AUTH <password>` first. Until then only `HELLO`, `HELP` and `AUTH` work,
other commands answer `ERROR password needed: AUTH <password>`, and no events
are pushed. Changing the password closes the way for connections signed in
with the old one. The protocol is not encrypted: keep the box on a network you
trust, or turn the server off on the Room tab.

For anything beyond these commands, the REST API (`docs/ui.md`) offers every
setting and feature over HTTP.

### Messages on the picture

```
MESSAGE Somebody is at the front door
MESSAGE seconds=10 color=FF9040 at=top Front door\nSomebody is there
MESSAGE seconds=2 level=45 Volume 45
MESSAGE
```

Options come first, in any order: `seconds` (5; up to 3600), `color` (RRGGBB),
`at` (`bottom` or `top`), `opacity` of the panel behind the text (88, in
percent) and `level` (draws a bar filled that far, in percent). `\n` in the
text starts a second line; 400 bytes at most. A new message takes the place of
the one before. Messages show over films, Kodi's menus and HDMI sources, not
over Kestrel's own menu, and not on a black screen with no input: one sent then
is not kept for later.
