-- SPDX-License-Identifier: GPL-3.0-or-later
-- Kestrel video processor for Control4: speaks the automation protocol
-- (docs/automation.md) over one TCP connection that stays open.
-- Written from the public DriverWorks documentation; no SDK sample code.

DRIVER_VERSION = "1"

local PROXY = 5001
local NET, PORT = 6001, 44077
local BEAT_MS = 30000    -- something is asked this often, which also finds dead connections
local REPEAT_MS = 250    -- a held arrow key
local REPEAT_MAX = 60    -- ...at most this often, in case the release gets lost
local SKIP_S, SCAN_S = 30, 10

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
}

local VARIABLE_OF = {
  playback = "PLAYBACK", hdr = "CONTENT", aspect = "FILM_SHAPE", ratio = "FILM_RATIO",
  input_name = "INPUT_NAME", input = "INPUT_TYPE", title = "TITLE", lock = "SHAPE_LOCK",
}

local EVENT_OF = {
  ["playback playing"] = "Playing", ["playback paused"] = "Paused",
  ["playback ended"] = "Film Ended", ["playback idle"] = "Stopped",
  ["playback menu"] = "Kodi Menus",
  ["hdr hdr"] = "HDR Content", ["hdr sdr"] = "SDR Content",
  ["aspect narrow"] = "Shape Narrow", ["aspect medium"] = "Shape Medium", ["aspect wide"] = "Shape Scope",
  ["game on"] = "Game Mode On", ["game off"] = "Game Mode Off",
}

local PLAY_STATE = { playing = "PLAY", paused = "PAUSE", ended = "STOP", idle = "STOP", menu = "STOP" }

-- One value, from an event or an answer. Programming runs only on a change, and
-- not for the first value the driver sees: a restarted controller must not move
-- the masking or the lights in the middle of a film. What changed while the
-- connection was down does run it.
local function learn(name, value)
  if value == "-" then value = "" end
  local old = K.state[name]
  if old == value then return end
  K.state[name] = value
  if VARIABLE_OF[name] then
    C4:SetVariable(VARIABLE_OF[name], value)
  elseif name == "game" then
    C4:SetVariable("GAME_MODE", value == "on" and "1" or "0")
  end
  if name == "playback" and PLAY_STATE[value] then
    C4:SendToProxy(PROXY, PLAY_STATE[value], {}, "NOTIFY")
  end
  if old == nil then return end
  local event = EVENT_OF[name .. " " .. value]
  if event then C4:FireEvent(event) end
  if name == "input_name" then C4:FireEvent("Input Changed") end
  if name == "aspect" or name == "ratio" then
    -- The ratio comes with the shape: tell programming once, when both are known.
    K.shape_news = true
  end
end

local function shape_event()
  if K.shape_news then
    K.shape_news = false
    C4:FireEvent("Shape Or Ratio Changed")
  end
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
    shape_event()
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
  command("INPUTS", function(ok, text) if ok then K.inputs = split(text, "\t") end end)
  command("PROFILES", function(ok, text) if ok then K.profiles = split(text, "\t") end end)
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
      shape_event()
    else
      learn(name, value)
    end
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
  ["Stop Film"] = function() film("STOP") end,
  ["Save Settings"] = function() command("SAVE") end,
  ["Send Command"] = function(p)
    command(p["Command"], function(ok, text)
      print("Kestrel: " .. p["Command"] .. " -> " .. (ok and "OK " or "ERROR ") .. text)
    end)
  end,
}

ACTIONS = {
  Reconnect = reconnect,
}

function ExecuteCommand(name, params)
  params = params or {}
  if name == "LUA_ACTION" then
    local action = ACTIONS[params.ACTION]
    if action then action() end
    return
  end
  for _, value in pairs(params) do
    if tostring(value):find("[\r\n]") then return end  -- one command, not two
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
  end
end

-- ---- life of the driver ---------------------------------------------------

function OnDriverInit()
  for _, v in ipairs(VARIABLES) do
    C4:AddVariable(v[1], v[2], v[3], true, false)
  end
end

function OnDriverLateInit()
  C4:UpdateProperty("Driver Version", DRIVER_VERSION)
  if not K.online then show_status("Not connected: set the address on the Network tab") end
  timer("beat", BEAT_MS, beat, true)
end

function OnDriverDestroyed()
  for name in pairs(K.timers) do stop_timer(name) end
end
