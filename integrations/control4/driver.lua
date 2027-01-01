-- SPDX-License-Identifier: GPL-3.0-or-later
-- Kestrel video processor for Control4: speaks the automation protocol
-- (docs/automation.md) over one TCP connection that stays open.
-- Written from the public DriverWorks documentation; no SDK sample code.

DRIVER_VERSION = "2"

local PROXY = 5001       -- the player: films, and the remote
local SWITCH = 5002      -- the HDMI inputs in front of it
local VIDEO_IN, AUDIO_IN, INPUTS = 1000, 3000, 8
local VIDEO_OUT, AUDIO_OUT = 2001, 4001
local NET, PORT = 6001, 44077
local BEAT_MS = 30000    -- something is asked this often, which also finds dead connections
local REPEAT_MS = 250    -- a held arrow key
local REPEAT_MAX = 60    -- ...at most this often, in case the release gets lost
local SKIP_S, SCAN_S = 30, 10
local WANTED_S = 60      -- an input chosen while Kestrel was not there yet
local BY_ORDER = "Same place in Kestrel's list"

-- What is known about the box.
local K = {}

local function reset()
  K.online = false    -- the socket is up
  K.ready = false     -- signed in, commands are answered
  K.buffer = ""
  K.waiting = {}      -- callbacks, in the order of the commands sent
  K.missed = 0
  K.greeted = false
end
reset()
K.state = {}          -- last known values; kept while the connection is down
K.inputs, K.profiles = {}, {}
K.timers = {}
K.room = {}           -- volume and mute of the room

-- ---- helpers --------------------------------------------------------------

local function debug(text)
  if Properties and Properties["Debug"] == "On" then
    print("Kestrel: " .. text)
  end
end

local function stop_timer(name)
  if K.timers[name] then
    K.timers[name]:Cancel()
    K.timers[name] = nil
  end
end

local function timer(name, ms, fn, again)
  stop_timer(name)
  K.timers[name] = C4:SetTimer(ms, fn, again or false)
end

local function split(text, sep)
  local out = {}
  for part in (text .. sep):gmatch("(.-)" .. sep) do
    if part ~= "" then out[#out + 1] = part end
  end
  return out
end

local function show_status(text)
  C4:UpdateProperty("Connection", text)
end

-- ---- variables and events -------------------------------------------------

-- Always in this order: Composer programming refers to them by number.
local VARIABLES = {
  { "CONNECTED", "0", "BOOL" },
  { "PLAYBACK", "", "STRING" },    -- playing, paused, ended, menu, idle
  { "CONTENT", "", "STRING" },     -- hdr, sdr
  { "FILM_SHAPE", "", "STRING" },  -- narrow, medium, wide
  { "FILM_RATIO", "", "STRING" },  -- 2.39
  { "INPUT_NAME", "", "STRING" },  -- as named on Kestrel's Input page
  { "INPUT_TYPE", "", "STRING" },  -- file, decklink, v4l2, kodi, ...
  { "GAME_MODE", "0", "BOOL" },
  { "TITLE", "", "STRING" },
  { "SHAPE_LOCK", "", "STRING" },  -- auto, hold, widen, ratio 2.39
  { "FILM_RATIO_X100", "0", "NUMBER" }, -- 239, to compare as a number
  { "SIGNAL", "", "STRING" },      -- locked, none; empty: not an HDMI source
  { "SOURCE_RESOLUTION", "", "STRING" }, -- 3840x2160
  { "SOURCE_RATE", "", "STRING" }, -- 23.976
  { "DETECTED_RATIO", "", "STRING" },    -- also while the shape is locked
  { "HDR_MASTERING_NITS", "0", "NUMBER" },
  { "HDR_MAX_CLL", "0", "NUMBER" },
  { "HDR_MAX_FALL", "0", "NUMBER" },
  { "OUTPUT_RESOLUTION", "", "STRING" },
  { "OUTPUT_RATE", "", "STRING" },
  { "OUTPUT_MODE", "", "STRING" }, -- sdr_bt709, sdr_bt2020, hdr10
  { "PICTURE_DELAY_MS", "0", "NUMBER" },
  { "TONE_MAPPING_BRIGHTNESS", "0", "FLOAT" },
  { "SMOOTH_MOTION", "0", "BOOL" },
  { "UNSAVED_CHANGES", "0", "BOOL" },
  { "MINUTES_LEFT", "0", "NUMBER" },     -- of a film; 0: none, or not known
  -- Writing to these shows something on the screen.
  { "QUICK_MESSAGE", "", "STRING", true },
  { "MESSAGE1", "", "STRING", true },    -- kept until MESSAGE2 is written
  { "MESSAGE2", "", "STRING", true },    -- shows both lines
  { "VOLUME_DISPLAY", "0", "NUMBER", true },
}

local VARIABLE_OF = {
  playback = "PLAYBACK", hdr = "CONTENT", aspect = "FILM_SHAPE", ratio = "FILM_RATIO",
  input_name = "INPUT_NAME", input = "INPUT_TYPE", title = "TITLE", lock = "SHAPE_LOCK",
  signal = "SIGNAL", resolution = "SOURCE_RESOLUTION", fps = "SOURCE_RATE", detected = "DETECTED_RATIO",
  out_resolution = "OUTPUT_RESOLUTION", out_hz = "OUTPUT_RATE", out_mode = "OUTPUT_MODE",
}
local NUMBER_OF = {
  mastering_nits = "HDR_MASTERING_NITS", max_cll = "HDR_MAX_CLL", max_fall = "HDR_MAX_FALL",
  delay_ms = "PICTURE_DELAY_MS", brightness = "TONE_MAPPING_BRIGHTNESS", minutes_left = "MINUTES_LEFT",
}
local BOOL_OF = { game = "GAME_MODE", motion = "SMOOTH_MOTION", unsaved = "UNSAVED_CHANGES" }

-- Events for each usual ratio; a film counts for the nearest.
local RATIOS = {
  { 1.33, "Ratio 1.33" }, { 1.66, "Ratio 1.66" }, { 1.78, "Ratio 1.78" }, { 1.85, "Ratio 1.85" },
  { 2.00, "Ratio 2.00" }, { 2.20, "Ratio 2.20" }, { 2.38, "Ratio 2.35 to 2.40" }, { 2.76, "Ratio 2.76" },
}
local function ratio_event(value)
  local ratio, best, name = tonumber(value), nil, nil
  for _, r in ipairs(RATIOS) do
    local off = ratio and math.abs(ratio - r[1]) / r[1]
    if off and off < 0.1 and (not best or off < best) then best, name = off, r[2] end
  end
  return name
end

local EVENT_OF = {
  ["playback playing"] = "Playing", ["playback paused"] = "Paused",
  ["playback ended"] = "Film Ended", ["playback idle"] = "Stopped",
  ["playback menu"] = "Kodi Menus",
  ["hdr hdr"] = "HDR Content", ["hdr sdr"] = "SDR Content",
  ["aspect narrow"] = "Shape Narrow", ["aspect medium"] = "Shape Medium", ["aspect wide"] = "Shape Scope",
  ["game on"] = "Game Mode On", ["game off"] = "Game Mode Off",
  ["signal locked"] = "Signal Found", ["signal none"] = "Signal Lost",
}

local PLAY_STATE = { playing = "PLAY", paused = "PAUSE", ended = "STOP", idle = "STOP", menu = "STOP" }

-- One value, from an event or an answer. Programming runs only on a change, and
-- not for the first value the driver sees: a restarted controller must not move
-- the masking or the lights in the middle of a film. What changed while the
-- connection was down does run it.
local tell_switch  -- further down

local function learn(name, value)
  if value == "-" then value = "" end
  local old = K.state[name]
  if old == value then return end
  K.state[name] = value
  if VARIABLE_OF[name] then
    C4:SetVariable(VARIABLE_OF[name], value)
  elseif NUMBER_OF[name] then
    C4:SetVariable(NUMBER_OF[name], tonumber(value) and value or "0")
  elseif BOOL_OF[name] then
    C4:SetVariable(BOOL_OF[name], (value == "on" or value == "yes") and "1" or "0")
  end
  if name == "ratio" then
    C4:SetVariable("FILM_RATIO_X100", tostring(math.floor((tonumber(value) or 0) * 100 + 0.5)))
  elseif name == "input_name" then
    tell_switch()
  end
  if name == "playback" and PLAY_STATE[value] then
    C4:SendToProxy(PROXY, PLAY_STATE[value], {}, "NOTIFY")
  end
  if old == nil then return end
  local event = EVENT_OF[name .. " " .. value]
  if event then C4:FireEvent(event) end
  if name == "input_name" then C4:FireEvent("Input Changed") end
  if name == "ratio" and value ~= "" then
    local now = ratio_event(value)
    if now and now ~= ratio_event(old) then C4:FireEvent(now) end
  end
  -- Nothing shown any more is no other format.
  if value ~= "" and (name == "resolution" or name == "fps") then K.source_news = true end
  if name == "out_resolution" or name == "out_hz" or name == "out_mode" then K.output_news = true end
  if name == "aspect" or name == "ratio" then
    -- The ratio comes with the shape: tell programming once, when both are known.
    K.shape_news = true
  end
end

-- What comes in several parts is told once, when all are known.
local function group_events()
  if K.shape_news then C4:FireEvent("Shape Or Ratio Changed") end
  if K.source_news then C4:FireEvent("Source Format Changed") end
  if K.output_news then C4:FireEvent("Output Format Changed") end
  K.shape_news, K.source_news, K.output_news = false, false, false
end

local function learn_format(prefix, text)  -- "3840x2160 23.976", "3840x2160 59.940 hdr10"
  local size, rate, mode = text:match("^(%d+x%d+) (%S+) ?(%S*)$")
  if prefix == "" then
    learn("resolution", size or "")
    learn("fps", rate or "")
  else
    learn("out_resolution", size or "")
    learn("out_hz", rate or "")
    learn("out_mode", mode or "")
  end
end

-- Lights up before the credits: once per film, a set time before its end.
local function near_end(position, duration)
  local left = duration and position and (duration - position) / 60
  learn("minutes_left", left and tostring(math.max(0, math.floor(left + 0.5))) or "0")
  local before = tonumber(Properties["Nearly Over Minutes"]) or 5
  if not left or left > before then
    K.near_end = false
  elseif not K.near_end then
    K.near_end = true
    if K.state.playback == "playing" and K.looked_before then C4:FireEvent("Film Nearly Over") end
  end
  K.looked_before = true
end

-- ---- protocol -------------------------------------------------------------

-- Sends one command; fn(ok, text) gets the answer.
local function send(line, fn)
  if not K.online then
    debug("not connected, not sent: " .. line)
    return false
  end
  K.waiting[#K.waiting + 1] = fn or function(ok, text)
    if not ok then print("Kestrel refused " .. line .. ": " .. text) end
  end
  C4:SendToNetwork(NET, PORT, line .. "\r\n")
  return true
end

local function command(line, fn)
  if not K.ready then
    debug("not signed in, not sent: " .. line)
    return false
  end
  debug("> " .. line)
  return send(line, fn)
end

local function lists_changed()
  local names = {}
  for i, name in ipairs(K.inputs) do names[i] = i .. " " .. name end
  C4:UpdateProperty("Kestrel Inputs", table.concat(names, "; "))
  local key = table.concat(K.inputs, "\t")
  if key == K.listed then return end
  K.listed = key
  local choices = BY_ORDER
  for _, name in ipairs(K.inputs) do
    if not name:find(",", 1, true) then choices = choices .. "," .. name end  -- a comma parts the list
  end
  for i = 1, INPUTS do
    local property = "HDMI In " .. i
    local now = Properties[property] or BY_ORDER
    -- A name that is gone stays chosen: the box may only be starting.
    if not ("," .. choices .. ","):find("," .. now .. ",", 1, true) then
      C4:UpdatePropertyList(property, choices .. "," .. now, now)
    else
      C4:UpdatePropertyList(property, choices, now)
    end
  end
end

local function refresh()
  command("STATUS", function(ok, text)
    if not ok then return end
    for name, value in text:gmatch("(%S+)=(%S+)") do
      -- "-": not known yet, right after Kestrel's web UI service has started.
      if value ~= "-" and (name == "hdr" or name == "aspect" or name == "playback" or name == "input" or name == "game") then
        learn(name, value)
      end
    end
    -- Later ratios come with their event, once the shape has lasted a moment.
    local ratio = text:match("ratio=(%S+)")
    if K.state.aspect and not K.state.ratio and ratio then learn("ratio", ratio) end
    group_events()
  end)
  command("INPUT", function(ok, text)
    -- The first answer that needs the picture engine, not only the web UI service.
    if text:find("password needed", 1, true) then  -- set or changed on the box
      K.ready = false
      show_status("Kestrel asks for a password")
      return
    end
    show_status(ok and "Connected" or "Connected, but the picture engine does not answer")
    if ok then learn("input_name", text) end
  end)
  command("TITLE", function(ok, text) if ok then learn("title", text) end end)
  command("ASPECT", function(ok, text)
    if ok then learn("lock", text:match("^ratio .*") or text:match("^%S+") or "") end
  end)
  command("INPUTS", function(ok, text)
    if ok then
      K.inputs = split(text, "\t")
      lists_changed()
      tell_switch()
    end
  end)
  command("INFO", function(ok, text)
    if not ok then return end
    local i = {}
    for name, value in text:gmatch("(%S+)=(%S+)") do i[name] = value ~= "-" and value or nil end
    learn("signal", i.signal or "")
    learn("resolution", i.width and i.height and (i.width .. "x" .. i.height) or "")
    learn("fps", i.fps or "")
    learn("detected", i.detected or "")
    for _, name in ipairs({ "mastering_nits", "max_cll", "max_fall", "delay_ms", "brightness", "motion", "unsaved" }) do
      learn(name, i[name] or "")
    end
    learn("out_resolution", i.out_width and i.out_height and (i.out_width .. "x" .. i.out_height) or "")
    learn("out_hz", i.out_hz or "")
    learn("out_mode", i.out_mode or "")
    group_events()
    near_end(tonumber(i.position or "0"), tonumber(i.duration))
  end)
  command("PROFILES", function(ok, text) if ok then K.profiles = split(text, "\t") end end)
end

-- ---- on the screen ---------------------------------------------------------

local COLORS = {
  White = "FFFFFF", Yellow = "FFD84A", Orange = "FF9040", Red = "FF4030", Green = "50D070", Blue = "60A8FF",
}

-- Options Kestrel understands, from the properties unless given.
local function message(text, o)
  o = o or {}
  text = tostring(text or ""):gsub("[\r\n]+", "\\n")
  if #text > 300 then  -- cut between letters, not inside one
    text = text:sub(1, 300):gsub("[\192-\255][\128-\191]*$", "")
  end
  local color = COLORS[o.color or Properties["Message Color"]]
  local custom = (Properties["Custom Message Color"] or ""):gsub("^#", "")
  if (o.color or Properties["Message Color"]) == "Custom" and custom:match("^%x%x%x%x%x%x$") then color = custom end
  local line = "MESSAGE seconds=" .. (o.seconds or Properties["Message Seconds"] or "5")
    .. " at=" .. (o.at or Properties["Message Position"] or "Bottom"):lower()
    .. " opacity=" .. (Properties["Message Background"] or "88")
  if color then line = line .. " color=" .. color end
  if o.level then line = line .. " level=" .. o.level end
  return command(line .. " " .. text)
end

local function show_volume(level)
  level = math.floor((tonumber(level) or 0) + 0.5)
  message("Volume " .. level, { seconds = 2, level = math.max(0, math.min(100, level)) })
end

-- Stays until unmuted. Sent again with every beat, so a controller that goes
-- away does not leave it on the screen.
local function show_mute(on)
  if on then
    K.mute_shown = true
    message("Mute", { seconds = 90 })
  elseif K.mute_shown then
    K.mute_shown = false
    command("MESSAGE")
  end
end

-- The room's own volume and mute (in the order of Control4's room variables).
local ROOM_VOLUME, ROOM_MUTED = 1011, 1018

local function watch_room()
  local room = C4:RoomGetId()
  C4:UnregisterVariableListener(room, ROOM_VOLUME)
  C4:UnregisterVariableListener(room, ROOM_MUTED)
  K.room = {}
  if Properties["Show Room Volume"] == "On" then C4:RegisterVariableListener(room, ROOM_VOLUME) end
  if Properties["Show Room Mute"] == "On" then
    C4:RegisterVariableListener(room, ROOM_MUTED)
  else
    show_mute(false)
  end
end

function OnWatchedVariableChanged(device, variable, value)
  variable = tonumber(variable)
  local old = K.room[variable]
  K.room[variable] = value
  -- The first value comes with the listening: nothing changed.
  if old == nil or old == value then return end
  if variable == ROOM_MUTED then
    show_mute(value == "1" or value == "True" or value == "true")
  elseif variable == ROOM_VOLUME and not K.timers.volume then
    -- A held volume button: a few times a second is enough, the last one counts.
    timer("volume", 150, function()
      K.timers.volume = nil
      K.mute_shown = false
      show_volume(K.room[ROOM_VOLUME])
    end)
  end
end

function OnVariableChanged(name)
  local value = Variables[name]
  if name == "VOLUME_DISPLAY" then
    show_volume(value)
  elseif value == nil or value == "" then
    return
  elseif name == "QUICK_MESSAGE" then
    message(value)
    C4:SetVariable(name, "")  -- so that the same text counts again
  elseif name == "MESSAGE2" then
    message((Variables["MESSAGE1"] or "") .. "\n" .. value)
    C4:SetVariable(name, "")
  end
end

-- ---- the HDMI inputs --------------------------------------------------------

-- Which of Kestrel's inputs belongs to HDMI In n.
local function input_of(n)
  local chosen = Properties["HDMI In " .. n]
  if chosen and chosen ~= "" and chosen ~= BY_ORDER then return chosen end
  return K.inputs[n]
end

function tell_switch()
  for n = 1, INPUTS do
    if K.state.input_name ~= nil and K.state.input_name ~= "" and input_of(n) == K.state.input_name then
      if K.told ~= n then
        K.told = n
        C4:SendToProxy(SWITCH, "INPUT_OUTPUT_CHANGED", { INPUT = VIDEO_IN + n - 1, OUTPUT = VIDEO_OUT }, "NOTIFY")
        C4:SendToProxy(SWITCH, "INPUT_OUTPUT_CHANGED", { INPUT = AUDIO_IN + n - 1, OUTPUT = AUDIO_OUT }, "NOTIFY")
      end
      return
    end
  end
  K.told = nil
end

local function choose_input(n)
  if not K.ready then
    K.wanted, K.wanted_at = n, os.time()
    return
  end
  local name = input_of(n)
  if not name then
    print("Kestrel has no input " .. n .. ": name it on Kestrel's Input page, or choose one under Properties, HDMI In " .. n)
    return
  end
  command("INPUT " .. name)
end

local function switched(params)
  local id = tonumber(params.INPUT or params.INPUT_ID or "")
  if not id then return end
  local n = id >= AUDIO_IN and id - AUDIO_IN + 1 or id - VIDEO_IN + 1
  if n >= 1 and n <= INPUTS then choose_input(n) end
end

local function signed_in()
  K.ready = true
  C4:SetVariable("CONNECTED", "1")
  show_status("Connected")
  C4:FireEvent("Connected")
  send("HELLO", function(ok, text)
    if ok then C4:UpdateProperty("Kestrel Version", (text:gsub("^Kestrel%s*", ""))) end
  end)
  refresh()
  if K.wanted then
    local n = K.wanted
    K.wanted = nil
    -- After the names of the inputs have arrived.
    command("HELLO", function() if os.time() - K.wanted_at <= WANTED_S then choose_input(n) end end)
  end
end

local function sign_in()
  local password = Properties["Password"] or ""
  if password == "" then
    send("STATUS", function(ok, text)
      if ok then
        signed_in()
      else
        show_status("Kestrel asks for a password")
      end
    end)
    return
  end
  send("AUTH " .. password, function(ok, text)
    if ok then
      signed_in()
    else
      -- Not tried again by itself: five wrong tries lock the controller out for a minute.
      show_status("Not signed in: " .. text)
    end
  end)
end

local function line_in(line)
  K.missed = 0
  local name, value = line:match("^EVENT (%S+)%s?(.*)$")
  if name then
    debug("< " .. line)
    if name == "aspect" then
      local shape, ratio = value:match("^(%S+)%s*(%S*)")
      if ratio ~= "" then learn("ratio", ratio) end
      learn("aspect", shape or "")
    elseif name == "format" then
      learn_format("", value)
    elseif name == "output" then
      learn_format("out", value)
    else
      learn(name, value)
    end
    group_events()
    return
  end
  local word, rest = line:match("^(%S+)%s?(.*)$")
  if line == "OK Kestrel ready" and not K.greeted then
    K.greeted = true
    sign_in()
    return
  end
  local fn = table.remove(K.waiting, 1)
  if fn then fn(word == "OK", rest or "") end
end

function ReceivedFromNetwork(binding, port, data)
  if binding ~= NET then return end
  -- Anything from half a line to several may arrive at once.
  K.buffer = K.buffer .. data
  while true do
    local at = K.buffer:find("\n", 1, true)
    if not at then return end
    local line = K.buffer:sub(1, at - 1):gsub("\r$", "")
    K.buffer = K.buffer:sub(at + 1)
    if line ~= "" then line_in(line) end
  end
end

local function disconnected()
  local was = K.ready
  reset()
  stop_timer("repeat")
  show_status("Not connected")
  C4:SetVariable("CONNECTED", "0")
  if was then C4:FireEvent("Connection Lost") end
end

function OnConnectionStatusChanged(binding, port, status)
  if binding ~= NET then return end
  debug("network " .. status)
  if status == "ONLINE" then
    if K.online then return end
    reset()
    K.online = true
    show_status("Signing in")
  elseif K.online then
    disconnected()
  end
end

local function reconnect()
  C4:NetDisconnect(NET, PORT)
  disconnected()
  timer("reconnect", 1000, function()
    if not K.online then C4:NetConnect(NET, PORT) end
  end)
end

local function beat()
  if not K.online then return end  -- Director reconnects (keep_connection)
  if not K.ready then return end
  K.missed = K.missed + 1
  if K.missed > 2 then
    debug("no answer, connecting again")
    reconnect()
    return
  end
  refresh()
  if K.mute_shown then show_mute(true) end
end

-- ---- the remote and the on-screen controls --------------------------------

-- Stop, seek and pause are for films Kestrel plays itself. An HDMI source
-- keeps its picture, and is controlled at the source.
local function film(line)
  if K.state.input == "file" then
    command(line)
  else
    debug("no film is playing, not sent: " .. line)
  end
end

local function key(name) return function() command("KEY " .. name) end end

local function hold(action)
  return function()
    local left = REPEAT_MAX
    action()
    timer("repeat", REPEAT_MS, function()
      left = left - 1
      if left <= 0 or not K.ready then
        stop_timer("repeat")
      else
        action()
      end
    end, true)
  end
end

local function release() stop_timer("repeat") end

local BUTTONS = {
  UP = key("up"), DOWN = key("down"), LEFT = key("left"), RIGHT = key("right"),
  ENTER = key("ok"), CANCEL = key("back"), BACK = key("back"), RECALL = key("back"),
  MENU = key("menu"), INFO = key("info"),
  GUIDE = key("osd"),  -- Kestrel's own menu, also over Kodi's
  PLAY = function() film("PLAY") end,
  PAUSE = function() film("PAUSE") end,
  PLAYPAUSE = function() film(K.state.playback == "paused" and "PLAY" or "PAUSE") end,
  STOP = function() film("STOP") end,
  OFF = function() film("STOP") end,  -- the room was turned off
  SKIP_FWD = function() film("SEEK +" .. SKIP_S) end,
  SKIP_REV = function() film("SEEK -" .. SKIP_S) end,
  SCAN_FWD = function() film("SEEK +" .. SCAN_S) end,
  SCAN_REV = function() film("SEEK -" .. SCAN_S) end,
}
for _, name in ipairs({ "UP", "DOWN", "LEFT", "RIGHT", "SCAN_FWD", "SCAN_REV" }) do
  BUTTONS["START_" .. name] = hold(BUTTONS[name])
  BUTTONS["STOP_" .. name] = release
end

function ReceivedFromProxy(binding, name, params)
  if binding == SWITCH then
    if name == "SET_INPUT" or name == "SET_OUTPUT_INPUT" then
      switched(params or {})
    elseif name == "PULSE_INPUT" then
      command("INPUT NEXT")
    end
    return
  end
  if binding ~= PROXY then return end
  if BUTTONS[name] then
    BUTTONS[name]()
  else
    debug("no use for " .. tostring(name))
  end
end

-- ---- Composer: commands, actions, lists, properties -----------------------

local function switch(setting)
  return function(p) command("SET " .. setting .. " " .. (p["State"] == "On" and "true" or "false")) end
end

-- A choice, in words, of a setting's values.
local function choice(setting, param, words)
  return function(p)
    if words[p[param]] then command("SET " .. setting .. " " .. words[p[param]]) end
  end
end

local function number(setting, param, scale)
  return function(p)
    local n = tonumber(p[param])
    if n then command(("SET %s %.4f"):format(setting, n * (scale or 1))) end
  end
end

local EDGES = { Top = "aspect.mask_top", Bottom = "aspect.mask_bottom", Left = "aspect.mask_left", Right = "aspect.mask_right" }
local LOOKS = { Saturation = "look.saturation", Contrast = "look.contrast", Shadows = "look.shadows" }
local KEYS = { Menu = "menu", Info = "info", Up = "up", Down = "down", Left = "left", Right = "right", OK = "ok",
  Back = "back", ["Kestrel menu"] = "osd" }

COMMANDS = {
  ["Select Input"] = function(p) command("INPUT " .. p["Input"]) end,
  ["Load Profile"] = function(p) command("PROFILE " .. p["Profile"]) end,
  ["Lock Shape"] = function(p)
    local words = { ["Follow the film"] = "AUTO", ["Hold this shape"] = "HOLD", ["Only go wider"] = "WIDEN" }
    command("ASPECT " .. (words[p["Shape"]] or p["Shape"]), function(ok, text)
      if ok then learn("lock", text) else print("Kestrel refused the shape: " .. text) end
    end)
  end,
  ["Smooth Motion"] = switch("interp.enabled"),
  ["Tone Mapping Brightness"] = function(p) command("SET tonemap.brightness " .. p["Stops"]) end,
  ["Recall Lens Memory"] = function(p) command("LENS " .. p["Memory"]) end,
  ["Projector Picture Mode"] = function(p) command("PICTUREMODE " .. p["Code"]) end,
  ["Open Kestrel Menu"] = function() command("KEY osd") end,
  ["Press Key"] = function(p) if KEYS[p["Key"]] then command("KEY " .. KEYS[p["Key"]]) end end,
  ["Stop Film"] = function() film("STOP") end,
  ["Play Film"] = function() film("PLAY") end,
  ["Pause Film"] = function() film("PAUSE") end,
  ["Jump In Film"] = function(p) film(("SEEK %+d"):format(tonumber(p["Seconds"]) or 0)) end,
  ["Change Input"] = function(p) command(p["Direction"] == "Previous" and "INPUT PREVIOUS" or "INPUT NEXT") end,

  ["Show Message"] = function(p) message(p["Text"]) end,
  ["Show Two Lines"] = function(p) message((p["Line 1"] or "") .. "\n" .. (p["Line 2"] or "")) end,
  ["Show Message With Options"] = function(p)
    message(p["Text"], { color = p["Color"], seconds = p["Seconds"], at = p["Position"] })
  end,
  ["Show Volume"] = function(p) show_volume(p["Level"]) end,
  ["Show Mute"] = function(p)
    if p["State"] == "Off" then K.mute_shown = true end  -- also one shown before a restart
    show_mute(p["State"] == "On")
  end,
  ["Clear Message"] = function()
    K.mute_shown = false
    command("MESSAGE")
  end,

  ["Fill The Screen"] = choice("aspect.mode", "How", {
    ["Show all of the film"] = "fit", ["Fill the height"] = "fill_height", ["Fill the width"] = "fill_width",
    ["Stretch the sides"] = "nls", ["Cut off what does not fit"] = "crop_fill",
  }),
  ["Screen Shape"] = number("aspect.screen_aspect", "Ratio"),
  ["Mask An Edge"] = function(p)
    if EDGES[p["Edge"]] then number(EDGES[p["Edge"]], "Percent", 0.01)(p) end
  end,
  ["Anamorphic Lens"] = number("aspect.anamorphic_factor", "Factor"),
  ["Lens Memories Follow"] = choice("projector.follow", "What", {
    ["The film"] = "film", ["Always"] = "always", ["Off"] = "off",
  }),

  ["Tone Mapping"] = switch("tonemap.enabled"),
  ["Tone Mapping Curve"] = choice("tonemap.curve", "Curve", {
    Kestrel = "kestrel", Spline = "spline", ["BT.2390"] = "bt2390", ["BT.2446a"] = "bt2446a", Reinhard = "reinhard",
    Mobius = "mobius", Hable = "hable", Clip = "clip",
  }),
  ["Step Brightness"] = function(p)
    local n = tonumber(p["Stops"])
    if n then command(("ADJUST tonemap.brightness %+.2f"):format(n)) end
  end,
  ["Picture Look"] = function(p)
    if LOOKS[p["Control"]] then number(LOOKS[p["Control"]], "Value")(p) end
  end,
  ["Smooth Motion Strength"] = number("interp.strength", "Percent", 0.01),
  ["AI Upscaling"] = choice("scaling.ai_upscaler", "Model", {
    Off = "off", Fast = "artcnn_c4f16", Fine = "artcnn_c4f32",
  }),
  ["Smooth Banding"] = switch("scaling.deband"),
  ["Game Mode"] = choice("input.game_mode", "Mode", { Automatic = "auto", On = "on", Off = "off" }),
  ["Subtitles"] = choice("subtitles.mode", "Show", {
    Automatic = "auto", Off = "off", ["Forced only"] = "forced", On = "on",
  }),
  ["Film Sound Delay"] = number("audio.delay_ms", "Milliseconds"),
  ["Compare"] = choice("compare.mode", "With", { Off = "off", ["The unprocessed picture"] = "original" }),
  ["Test Pattern"] = function(p)
    command("PATTERN " .. (p["Pattern"] or "Off"):lower():gsub(" ", "_"))
  end,

  ["Change Setting"] = function(p) command("SET " .. p["Setting"] .. " " .. p["Value"]) end,
  ["Undo Unsaved Changes"] = function() command("REVERT") end,
  ["Save Settings"] = function() command("SAVE") end,
  ["Send Command"] = function(p)
    command(p["Command"], function(ok, text)
      print("Kestrel: " .. p["Command"] .. " -> " .. (ok and "OK " or "ERROR ") .. text)
    end)
  end,
}

ACTIONS = {
  Reconnect = reconnect,
  TestMessage = function()
    if not message("Hello from Control4") then print("Kestrel: not connected") end
  end,
  ShowState = function()
    print("Kestrel: " .. (Properties["Connection"] or ""))
    for _, v in ipairs(VARIABLES) do print(("  %-24s %s"):format(v[1], tostring(Variables[v[1]] or ""))) end
  end,
}

function ExecuteCommand(name, params)
  params = params or {}
  if name == "LUA_ACTION" then
    local action = ACTIONS[params.ACTION]
    if action then action() end
    return
  end
  for _, value in pairs(params) do
    -- One command, not two. (Messages turn a line break into a second line.)
    if tostring(value):find("[\r\n]") and not name:find("^Show ") then return end
  end
  if COMMANDS[name] then COMMANDS[name](params) end
end

-- Composer fills the lists with the box's own names.
function GetCommandParamList(name, param)
  if param == "Input" then return K.inputs end
  if param == "Profile" then return K.profiles end
  return {}
end

function OnPropertyChanged(name)
  if name == "Password" and K.online then
    reconnect()
  elseif name == "Show Room Volume" or name == "Show Room Mute" then
    watch_room()
  elseif name:find("^HDMI In ") then
    K.told = nil
    tell_switch()
  end
end

-- ---- life of the driver ---------------------------------------------------

function OnDriverInit()
  for _, v in ipairs(VARIABLES) do
    C4:AddVariable(v[1], v[2], v[3], not v[4], false)
  end
end

function OnDriverLateInit()
  C4:UpdateProperty("Driver Version", DRIVER_VERSION)
  if not K.online then show_status("Not connected: set the address on the Network tab") end
  timer("beat", BEAT_MS, beat, true)
  watch_room()
end

function OnDriverDestroyed()
  for name in pairs(K.timers) do stop_timer(name) end
end
