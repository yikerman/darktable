-- This file is part of darktable,
-- Copyright (C) 2026 darktable developers.
-- SPDX-License-Identifier: GPL-3.0-or-later

-- Widgets, panels and the selection for scripts in the desktop. The widget
-- tables own their callbacks and children, the host only owns GTK objects.
local host = ...
local dt = require "darktable"
local internal = dt.internal
local unavailable = internal.unavailable
dt.configuration.has_gui = true

-- widgets -----------------------------------------------------------------

local Widget = {}
local widgets = setmetatable({}, { __mode = "v" })
local mounted = {} -- panels in the window keep their widgets
local last = 0

local function is_widget(value) return getmetatable(value) == Widget end
local function callback_name(self, key)
  local name = type(key) == "string" and key:match("^(.*)_callback$")
  return name and (name == "reset" or host.kinds[self.kind][name]) and name
end

function Widget.__index(self, key)
  if type(key) == "number" then return self.children[key] end
  if self.kind == "stack" and key == "active" then return self.page or nil end
  local signal = callback_name(self, key)
  if signal then return self.callbacks[signal] end
  return host.get(self.handle, key)
end

function Widget.__newindex(self, key, value)
  local signal = callback_name(self, key)
  if type(key) == "number" then
    local children = self.children
    if key < 1 or key > #children + 1 then error("Invalid index for " .. self.kind .. " : " .. key, 0) end
    if self.kind == "combobox" then
      if value == nil then table.remove(children, key) else children[key] = tostring(value) end
      host.set_items(self.handle, children)
    elseif value == nil then
      if children[key] then
        host.remove(self.handle, children[key].handle)
        table.remove(children, key)
      end
    elseif key <= #children then error("a child can only be appended or removed", 0)
    else
      if not is_widget(value) then error("a child must be a widget", 0) end
      host.insert(self.handle, value.handle)
      children[key] = value
      if self.kind == "stack" and not self.page then rawset(self, "page", value) end
    end
  elseif self.kind == "stack" and key == "active" then
    local page = is_widget(value) and value or self.children[value]
    if not page then error("no such page", 0) end
    host.show(self.handle, page.handle)
    rawset(self, "page", page)
  elseif signal then
    if value ~= nil and type(value) ~= "function" then error(key .. " must be a function", 0) end
    self.callbacks[signal] = value
  else host.set(self.handle, key, value) end
end

function Widget.__len(self) return #self.children end
function Widget.__tostring(self) return self.kind .. " widget" end

-- choices, children and limits come before the values that depend on them
local late = { value = true, selected = true, active = true }
function Widget.__call(self, settings)
  for _, child in ipairs(settings) do self[#self.children + 1] = child end
  for pass = 1, 2 do
    for key, value in pairs(settings) do
      if type(key) ~= "number" and (late[key] or false) == (pass == 2) then self[key] = value end
    end
  end
  return self
end

function dt.new_widget(kind)
  if not host.kinds[kind] then error("unknown widget type " .. tostring(kind), 0) end
  last = last + 1
  local self = setmetatable({ kind = kind, handle = host.create(kind, last), children = {}, callbacks = {}, id = last,
                              page = false }, Widget)
  widgets[last] = self
  return self
end

local function reset(widget)
  for _, child in ipairs(widget.children) do if is_widget(child) then reset(child) end end
  if widget.callbacks.reset then widget.callbacks.reset(widget) end
end

-- panels ------------------------------------------------------------------

dt.gui = { views = {}, libs = {} }
for name, label in pairs { lighttable = "lighttable", darkroom = "darkroom", map = "map", print = "print",
                           slideshow = "slideshow", tethering = "tethering" } do
  dt.gui.views[name] = setmetatable({ id = name, name = label }, { __tostring = function(v) return v.id end })
end

local Lib = internal.class({}, function(self, key)
  if key == "visible" then return self.widget.visible end
  if key == "id" then return self.plugin_name end
  unavailable("lib." .. tostring(key), "the panel host does not report it")
end, function(self, key, value)
  if key ~= "visible" then unavailable("lib." .. tostring(key), "the panel host does not control it") end
  self.widget.visible = value
end, { __tostring = function(self) return self.plugin_name end })
function Lib:reset() reset(self.widget) end

function dt.register_lib(plugin_name, name, expandable, resetable, containers, widget, view_enter, view_leave)
  if dt.gui.libs[plugin_name] then error("lib " .. plugin_name .. " is already registered", 0) end
  if not is_widget(widget) then error("a lib needs a widget", 0) end
  local places, views = {}, {}
  for view, place in pairs(containers) do
    local id = type(view) == "table" and view.id or view
    places[#places + 1] = { view = id, container = place[1], position = place[2] }
    views[id] = true
  end
  host.mount(plugin_name, name, expandable and true or false, resetable and true or false, places,
             widget.handle, widget.id)
  mounted[widget.id] = widget
  local lib = setmetatable({ plugin_name = plugin_name, name = name, expandable = expandable, widget = widget,
                             views = views, enter = view_enter, leave = view_leave }, Lib)
  dt.gui.libs[plugin_name] = lib
end

local current = host.view
function dt.gui.current_view() return dt.gui.views[current] end

-- selection ---------------------------------------------------------------

function dt.gui.selection(chosen)
  local before = internal.photographs(host.selection())
  if chosen then
    local ids = {}
    for i, photo in ipairs(chosen) do ids[i] = photo.id end
    host.select(ids)
  end
  return before
end

setmetatable(dt.gui, { __index = function(_, key)
  if key == "hovered" then return internal.image(host.hovered()) end
  if key == "action_images" then return internal.photographs(host.targets()) end
  local reasons = {
    action = "controls have no script address, use image:change", mimic = "controls have no script address",
    create_job = "there is no progress display for scripts",
  }
  if reasons[key] or tostring(key):match("^panel_") then
    unavailable("gui." .. key, reasons[key] or "side panels are not under script control")
  end
end })

-- called by the host with a widget ID and signal, or with a view change ----

return function(target, signal)
  if signal == "view" then
    local old = dt.gui.views[current]
    current = target
    local new = dt.gui.views[current]
    for _, lib in pairs(dt.gui.libs) do
      if rawget(lib, "leave") and old and lib.views[old.id] then lib.leave(lib, old, new) end
      if rawget(lib, "enter") and new and lib.views[new.id] then lib.enter(lib, old, new) end
    end
    return dt.trigger("view-changed", old, new)
  end
  if signal == "loaded" then return dt.trigger("darkroom-image-loaded", true, internal.image(target)) end
  if signal == "selection" then return dt.trigger("selection-changed") end
  if signal == "hover" then return dt.trigger("mouse-over-image-changed", internal.image(target)) end
  local widget = widgets[target]
  if not widget then return end
  if signal == "reset" then return reset(widget) end
  local run = widget.callbacks[signal]
  if run then run(widget) end
end
