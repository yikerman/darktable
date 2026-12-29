-- This file is part of darktable,
-- Copyright (C) 2026 darktable developers.
-- SPDX-License-Identifier: GPL-3.0-or-later

-- The scripting interface over the shared commands. Every change goes through
-- dt.command, so a script sees the same targets, checks and outcomes as any
-- other client. A capability without a service raises an error that says so.
local host = ...
local dt = {}

local function unavailable(what, why)
  error(what .. " is unavailable - " .. why, 0)
end

local function missing(reasons)
  return function(name)
    local why = reasons[name]
    if why then return function() unavailable(name, why) end end
  end
end

-- commands ----------------------------------------------------------------

local failure = {
  __tostring = function(e) return e.status .. " - " .. e.message end,
  __concat = function(a, b) return tostring(a) .. tostring(b) end,
}

-- returns {status, message, result, png} without raising an error
local writes = host.configuration.commands
local generation = 0
function dt.request(name, arguments)
  local reply = host.command(name, arguments or {})
  if writes[name] then generation = generation + 1 end
  return reply
end

function dt.command(name, arguments)
  local reply = dt.request(name, arguments)
  if reply.status ~= "completed" then error(setmetatable(reply, failure), 0) end
  return reply.result, reply.png
end
dt.commands = {}
for name in pairs(host.configuration.commands) do dt.commands[#dt.commands + 1] = name end
table.sort(dt.commands)

-- objects -----------------------------------------------------------------

local Image, Film, Tag, Style = {}, {}, {}, {}
local images = setmetatable({}, { __mode = "v" })

local function class(methods, get, set, extra)
  methods.__index = function(self, key)
    if type(key) == "number" then return methods.item and methods.item(self, key) end
    if methods[key] ~= nil then return methods[key] end
    return get(self, key)
  end
  methods.__newindex = set or function(_, key) error("cannot set " .. tostring(key), 0) end
  for key, value in pairs(extra or {}) do methods[key] = value end
  return methods
end

local function is(value, methods) return type(value) == "table" and getmetatable(value) == methods end

local function image(id)
  if not id then return nil end
  local known = images[id]
  if not known then
    known = setmetatable({ id = id }, Image)
    images[id] = known
  end
  return known
end

local function photographs(rows)
  local result = {}
  for i, row in ipairs(rows) do result[i] = image(type(row) == "table" and row.id or row) end
  return result
end

-- the old functions accept their two operands in either order
local function pick(methods, a, b)
  if is(a, methods) then return a, b end
  if is(b, methods) then return b, a end
  error("wrong arguments", 0)
end

local function folder_of(path) return path:match("^(.*)/[^/]*$") or "" end
local function name_of(path) return path:match("[^/]*$") end

local function facts(self) return dt.command("get_image", { image = self.id }) end
local function update(self, fields) dt.command("set_metadata", { images = { self.id }, fields = fields }) end

local no_record = "the catalog does not record it"
local by_source = "versions of one original always form a group"
local image_gaps = missing {
  apply_sidecar = "edits live in the catalog, there are no sidecar files",
  drop_cache = "previews are not kept on disk",
  generate_cache = "previews are not kept on disk",
  group_with = by_source, make_group_leader = by_source,
}
local image_absent = {
  sidecar = "edits live in the catalog, there are no sidecar files",
  local_copy = "offline copies have no service yet", has_txt = no_record, is_altered = no_record,
  is_hdr = no_record, is_ldr = no_record, change_timestamp = no_record, import_timestamp = no_record,
  export_timestamp = no_record, print_timestamp = no_record, final_width = no_record, final_height = no_record,
  p_width = no_record, p_height = no_record, exif_exposure = no_record, exif_exposure_bias = no_record,
  exif_aperture = no_record, exif_iso = no_record, exif_focal_length = no_record,
  exif_focus_distance = no_record, exif_crop = no_record, exif_lens = no_record, exif_whitebalance = no_record,
  exif_flash = no_record, exif_exposure_program = no_record, exif_metering_mode = no_record,
}
local text_fields = {
  title = "title", description = "description", creator = "artist", publisher = "publisher",
  rights = "copyright", notes = "notes", version_name = "version_name", exif_maker = "make", exif_model = "model",
}
local colors = { red = true, yellow = true, green = true, blue = true, purple = true }

local function position(f)
  local latitude, longitude, elevation = (f.metadata.gps or ""):match("^([^,]+),([^,]+),?(.*)$")
  return { latitude = tonumber(latitude), longitude = tonumber(longitude), elevation = tonumber(elevation) }
end

local function same_original(self)
  local own = facts(self)
  local result = {}
  for _, other in ipairs(dt.command("list_images").images) do
    for _, path in ipairs(other.paths) do
      if path == own.path then result[#result + 1] = image(other.id) end
    end
  end
  return result
end

class(Image, function(self, key)
  local gap = image_gaps(key)
  if gap then return gap end
  if text_fields[key] then return facts(self).metadata[text_fields[key]] or "" end
  if colors[key] then
    for _, color in ipairs(facts(self).colors) do if color == key then return true end end
    return false
  end
  if key == "is_raw" then return dt.command("get_metadata", { image = self.id }).camera.raw end
  if key == "group_leader" then return same_original(self)[1] end
  local f = facts(self)
  if key == "revision" then return f.revision end
  if key == "rating" then return f.rejected and -1 or f.rating end
  if key == "path" then return f.path and folder_of(f.path) end
  if key == "filename" then return f.path and name_of(f.path) end
  if key == "film" then return f.path and dt.films.new(folder_of(f.path)) end
  if key == "width" or key == "height" then return tonumber(f.metadata[key]) end
  if key == "aspect_ratio" then return tonumber(f.metadata.width) / tonumber(f.metadata.height) end
  if key == "latitude" or key == "longitude" or key == "elevation" then return position(f)[key] end
  if key == "exif_datetime_taken" then return f.metadata.capture_time or "" end
  if key == "duplicate_index" then
    for i, other in ipairs(same_original(self)) do if other == self then return i - 1 end end
  end
  if image_absent[key] then unavailable("image." .. key, image_absent[key]) end
  error("an image has no member " .. tostring(key), 0)
end, function(self, key, value)
  if text_fields[key] then update(self, { [text_fields[key]] = value })
  elseif colors[key] then dt.command("set_color_label", { images = { self.id }, color = key, on = value })
  elseif key == "rating" then
    if value == -1 then dt.command("set_rating", { images = { self.id }, reject = true })
    else dt.command("set_rating", { images = { self.id }, rating = value }) end
  elseif key == "exif_datetime_taken" then
    dt.command("set_location", { images = { self.id }, capture_time = value })
  elseif key == "latitude" or key == "longitude" or key == "elevation" then
    -- a position is complete or absent. the first coordinate waits for the second.
    local now = position(facts(self))
    local pending = rawget(self, "pending_position") or {}
    pending[key] = value
    if value == nil and key ~= "elevation" then
      rawset(self, "pending_position", nil)
      return dt.command("set_location", { images = { self.id }, clear = true })
    end
    rawset(self, "pending_position", pending)
    local latitude, longitude = pending.latitude or now.latitude, pending.longitude or now.longitude
    if latitude and longitude then
      dt.command("set_location", { images = { self.id }, latitude = latitude, longitude = longitude,
                                   elevation = pending.elevation or now.elevation })
      rawset(self, "pending_position", nil)
    end
  elseif image_absent[key] then unavailable("image." .. key, image_absent[key])
  else error("cannot set image." .. tostring(key), 0) end
end, {
  __tostring = function(self)
    local f = facts(self)
    return (f.path or "offline") .. "_" .. self.id
  end,
  __eq = function(a, b) return a.id == b.id end,
})

-- names the present revision. a command given this fails if another writer was faster.
function Image:pinned() return { id = self.id, revision = facts(self).revision } end
function Image:history() return dt.command("get_history", { image = self.id }).stack end
function Image:change(changes) return dt.command("change_edit", { image = self.id, changes = changes }) end
function Image:reset() dt.command("reset_history", { images = { self.id } }) end
function Image:duplicate()
  return image(dt.command("duplicate_version", { image = self.id, with_edit = false }).id)
end
function Image:duplicate_with_history() return image(dt.command("duplicate_version", { image = self.id }).id) end
function Image:delete() dt.command("remove_version", { image = self.id }) end
function Image:get_group_members() return same_original(self) end

function Image.apply_style(a, b)
  local self, style = pick(Image, a, b)
  dt.command("apply_style", { images = { self.id }, name = style.name })
end
function Image:create_style(name, description)
  if description and description ~= "" then unavailable("a style description", "styles only have a name") end
  dt.command("save_style", { image = self.id, name = name })
  return setmetatable({ name = name }, Style)
end

local function file_command(command)
  return function(a, b, name)
    local self, film = pick(Image, a, b)
    local to = film.path .. (name and "/" .. name or "")
    dt.command(command, { image = self.id, to = to })
    return self
  end
end
-- one original can have several locations, so a copy stays the same image
Image.move, Image.copy = file_command("move_file"), file_command("copy_file")

local function script_key(script, key)
  if not (script:match("^[%w_]+$") and key:match("^[%w_]+$")) then
    error("script names and keys may only contain letters, digits and underscores", 0)
  end
  return "lua_" .. script .. "_" .. key
end
local registered = {}
local function require_key(script, key)
  local name = script_key(script, key)
  if not registered[name] then error("metadata key '" .. name .. "' is not registered", 0) end
  return name
end
function Image:get_metadata(script, key) return facts(self).metadata[require_key(script, key)] or "" end
function Image:set_metadata(script, key, value) update(self, { [require_key(script, key)] = value }) end
dt.metadata = {
  register = function(script, key)
    registered[script_key(script, key)] = true
    return true
  end,
  exists = function(name) return registered[name] or false end,
}

-- a list that is read again whenever the catalog may have changed
local function collection(read, extra)
  local cached, seen
  local function rows(fresh)
    if fresh or seen ~= generation then
      seen = generation
      cached = read()
    end
    return cached
  end
  local methods = {}
  class(methods, function(_, key) return nil end, nil, extra)
  methods.item = function(_, i) return rows(i == 1)[i] end
  methods.__len = function() return #rows(true) end
  return setmetatable({}, methods)
end

local function listed(arguments)
  return function() return photographs(dt.command("list_images", arguments).images) end
end

-- films are the folders of the originals
class(Film, function(self, key)
  if key == "id" then return self.path end
end, nil, {
  item = function(self, i) return photographs(dt.command("list_images", { film_roll = self.path }).images)[i] end,
  __len = function(self) return dt.command("list_images", { film_roll = self.path, limit = 1 }).total end,
  __tostring = function(self) return self.path end,
  __eq = function(a, b) return a.path == b.path end,
  move_image = Image.move, copy_image = Image.copy,
})
function Film:delete()
  for _, member in ipairs(photographs(dt.command("list_images", { film_roll = self.path }).images)) do member:delete() end
end
dt.films = collection(function()
  local result = {}
  for i, roll in ipairs(dt.command("list_film_rolls")) do result[i] = setmetatable({ path = roll.folder }, Film) end
  return result
end, {
  new = function(path) return setmetatable({ path = (path:gsub("(.)/+$", "%1")) }, Film) end,
  delete = Film.delete,
})

dt.database = collection(listed {}, {
  import = function(path)
    local found = dt.command("import_images", { paths = { path } })
    local first = image(found.images[1])
    if #found.images == 0 then error("no photographs found", 0) end
    if #found.images == 1 and first.filename == name_of(path) then return first end
    return first.film
  end,
  get_image = function(id)
    local reply = dt.request("get_image", { image = id })
    return reply.status == "completed" and image(id) or nil
  end,
  duplicate = Image.duplicate, duplicate_with_history = Image.duplicate_with_history,
  delete = Image.delete, move_image = Image.move, copy_image = Image.copy,
})
dt.collection = collection(listed { collection = true })

-- a tag exists while something carries it
local function tagged(name) return photographs(dt.command("list_images", { tag = name }).images) end
class(Tag, function(_, key)
  if key == "flags" or key == "synonyms" then unavailable("tag." .. key, "tags only have a name") end
end, nil, {
  item = function(self, i) return tagged(self.name)[i] end,
  __len = function(self) return #tagged(self.name) end,
  __tostring = function(self) return self.name end,
  __eq = function(a, b) return a.name == b.name end,
})
function Tag.attach(a, b)
  local tag, photo = pick(Tag, a, b)
  dt.command("set_tags", { images = { photo.id }, attach = { tag.name } })
end
function Tag.detach(a, b)
  local tag, photo = pick(Tag, a, b)
  dt.command("set_tags", { images = { photo.id }, detach = { tag.name } })
end
function Tag:delete()
  local ids = {}
  for i, photo in ipairs(tagged(self.name)) do ids[i] = photo.id end
  if #ids > 0 then dt.command("set_tags", { images = ids, detach = { self.name } }) end
end
Image.attach_tag, Image.detach_tag = Tag.attach, Tag.detach
function Image:get_tags()
  local result = {}
  for i, name in ipairs(facts(self).tags) do result[i] = setmetatable({ name = name }, Tag) end
  return result
end
dt.tags = collection(function()
  local result = {}
  for i, tag in ipairs(dt.command("list_tags")) do result[i] = setmetatable({ name = tag.name }, Tag) end
  return result
end, {
  create = function(name)
    if type(name) ~= "string" or name == "" then error("a tag needs a name", 0) end
    return setmetatable({ name = name }, Tag)
  end,
  find = function(name)
    for _, tag in ipairs(dt.command("list_tags")) do
      if tag.name == name then return setmetatable({ name = name }, Tag) end
    end
  end,
  delete = Tag.delete, attach = Tag.attach, detach = Tag.detach, get_tags = Image.get_tags,
  get_tagged_images = function(tag) return tagged(tag.name) end,
})

local no_style_files = "there is no style file format yet"
local function style_items(self)
  local result = {}
  for i, item in ipairs(dt.command("get_style", { name = self.name }).stack) do
    result[i] = { num = item.instance, name = item.operation }
  end
  return result
end
class(Style, function(_, key)
  if key == "description" then unavailable("style.description", "styles only have a name") end
end, nil, {
  item = function(self, i) return style_items(self)[i] end,
  __len = function(self) return #style_items(self) end,
  __tostring = function(self) return self.name end,
  __eq = function(a, b) return a.name == b.name end,
  export = function() unavailable("style export", no_style_files) end,
})
Style.apply = Image.apply_style
function Style:delete() dt.command("delete_style", { name = self.name }) end
function Style:duplicate(name, description)
  if description and description ~= "" then unavailable("a style description", "styles only have a name") end
  dt.command("copy_style", { name = self.name, new_name = name })
  return setmetatable({ name = name }, Style)
end
dt.styles = collection(function()
  local result = {}
  for i, name in ipairs(dt.command("list_styles").styles) do result[i] = setmetatable({ name = name }, Style) end
  return result
end, {
  create = Image.create_style, apply = Image.apply_style, delete = Style.delete, duplicate = Style.duplicate,
  export = Style.export, import = function() unavailable("style import", no_style_files) end,
})

-- export ------------------------------------------------------------------

local Format, Storage = {}, {}
local format_settings = { quality = true, compression = true, depth = true, metadata = true, replace = true }
class(Format, function(_, key)
  if format_settings[key] or key == "max_width" or key == "max_height" then return nil end
  error("a format has no setting " .. tostring(key), 0)
end, function(self, key, value)
  if not format_settings[key] and key ~= "max_width" and key ~= "max_height" then
    unavailable("format setting " .. tostring(key), "exports have no such option")
  end
  rawset(self, key, value)
end)
-- a script owns the name it writes, so an earlier file is replaced
function Format:write_image(photo, path, upscale)
  local arguments = { images = { photo.id }, out_path = path, format = self.plugin_name, replace = true,
                      upscale = upscale and true or false, width = self.max_width, height = self.max_height }
  for key in pairs(format_settings) do
    if rawget(self, key) ~= nil then arguments[key] = rawget(self, key) end
  end
  return dt.command("export_images", arguments).items[1].file == "delivered"
end
function dt.new_format(name) return setmetatable({ plugin_name = name, name = name }, Format) end

local storages = {}
local no_storage = "it has no headless service"
class(Storage, function(_, key) return nil end, nil, {
  supports_format = function(self, format)
    local entry = storages[self.plugin_name]
    return not entry or not entry.supported or entry.supported(self, format)
  end,
})
function dt.new_storage(name)
  if name ~= "disk" and not storages[name] then unavailable("storage " .. name, no_storage) end
  return setmetatable({ plugin_name = name, name = storages[name] and storages[name].name or name }, Storage)
end

-- registers a destination for export_images. store returns false only if it
-- certainly sent nothing. an error leaves the delivery unknown, and it is not repeated.
function dt.register_storage(plugin_name, name, store, finalize, supported, initialize, widget)
  local self = setmetatable({ plugin_name = plugin_name, name = name }, Storage)
  host.add_destination(plugin_name,
    supported and function(format) return supported(self, dt.new_format(format)) and true or false end,
    initialize and function(format, ids, extra)
      local chosen = initialize(self, dt.new_format(format), photographs(ids), true, extra)
      return chosen and photographs(chosen) or ids
    end,
    function(id, path, format, number, total, extra)
      dt.trigger("intermediate-export-image", image(id), path, dt.new_format(format), self)
      local photo, target = image(id), dt.new_format(format)
      -- the event can unregister this storage or suspend past cancellation
      if not host.enter_store() then return false end
      return store and store(self, photo, target, path, number, total, true, extra)
    end,
    function(files, extra)
      local by_image = {}
      for _, file in ipairs(files) do by_image[image(file.image)] = file.path end
      if finalize then finalize(self, by_image, extra) end
    end)
  storages[plugin_name] = { name = name, supported = supported, widget = widget }
end
function dt.destroy_storage(plugin_name)
  host.remove_destination(plugin_name)
  storages[plugin_name] = nil
end

-- events ------------------------------------------------------------------

local events = {}
for _, name in ipairs { "collection-changed", "darkroom-image-history-changed", "exit", "inter-script-communication",
                        "intermediate-export-image", "post-import-film", "post-import-image" } do
  events[name] = { handlers = {} }
end
-- only a desktop announces these
for _, name in ipairs { "view-changed", "selection-changed", "mouse-over-image-changed", "darkroom-image-loaded",
                        "shortcut" } do
  events[name] = { handlers = {}, desktop = true }
end
events["pre-import"] = { handlers = {}, why = "imports are prepared off the script thread" }
events["pixelpipe-processing-complete"] = { handlers = {}, why = "renders do not announce their completion" }
events["image-group-information-changed"] = { handlers = {}, why = by_source }

local function event_named(name)
  return events[name] or error("unknown event type : " .. tostring(name), 0)
end
function dt.register_event(index, name, handler, ...)
  local event = event_named(name)
  if event.why then unavailable("event " .. name, event.why) end
  if event.desktop and not dt.configuration.has_gui then unavailable("event " .. name, "it needs the desktop") end
  if type(handler) ~= "function" then error("an event needs a function", 0) end
  for _, entry in ipairs(event.handlers) do
    if entry.index == index then error("duplicate index name " .. index .. " for event type " .. name, 0) end
  end
  event.handlers[#event.handlers + 1] = { index = index, run = handler, extra = table.pack(...) }
end
function dt.destroy_event(index, name)
  local handlers = event_named(name).handlers
  for i, entry in ipairs(handlers) do
    if entry.index == index then return table.remove(handlers, i) and nil end
  end
end
function dt.query_event(index, name)
  for _, entry in ipairs((events[name] or { handlers = {} }).handlers) do
    if entry.index == index then return true end
  end
  return false
end

function dt.trigger(name, ...)
  for _, entry in ipairs({ table.unpack(event_named(name).handlers) }) do
    -- a shortcut belongs to the handler registered with its label
    if name ~= "shortcut" or entry.extra[1] == (...) then
      local ok, message = pcall(entry.run, name, ...)
      if not ok then dt.print_error(tostring(message)) end
    end
  end
end
dt.util = { message = function(sender, receiver, message)
  host.dispatch(dt.trigger, "inter-script-communication", sender, receiver, message)
end }

-- services ----------------------------------------------------------------

for name, kind in pairs { print = "text", print_error = "error", print_log = "log", print_toast = "toast",
                          print_hinter = "hint" } do
  dt[name] = function(text) host.message(kind, tostring(text)) end
end

dt.control = {
  sleep = host.sleep, execute = host.execute, read = host.read, dispatch = host.dispatch,
}
setmetatable(dt.control, { __index = function(_, key) if key == "ending" then return host.ending() end end })

local configuration = host.configuration
configuration.commands = nil
configuration.version = "fork"
configuration.verbose = false
configuration.has_gui = false
configuration.running_os = "linux"
configuration.api_version_major, configuration.api_version_minor, configuration.api_version_patch = 10, 0, 0
configuration.api_version_suffix, configuration.api_version_string = "", "10.0.0"
function configuration.check_version(name, ...)
  for _, version in ipairs { ... } do
    if version[1] == configuration.api_version_major and version[2] <= configuration.api_version_minor then return end
  end
  error("Module " .. name .. " is not compatible with API " .. configuration.api_version_string, 0)
end
dt.configuration = configuration

local preferences = {}
local parse = {
  bool = function(text) return text == "true" end,
  integer = function(text) return math.tointeger(tonumber(text)) or 0 end,
  float = function(text) return tonumber(text) or 0.0 end,
}
local kinds = { enum = "string", dir = "string", file = "string", string = "string", lua = "string",
                bool = "boolean", integer = "number", float = "number" }
local function pref_kind(kind) return kinds[kind] or error("unknown preference type " .. tostring(kind), 0) end
local function own(script, key)
  if script == "darktable" then dt.command("get_conf") end
  return script .. "\0" .. key
end
dt.preferences = {
  -- the desktop shows registered preferences. headless clients only use the default.
  register = function(script, name, kind, label, tooltip, default, ...)
    local key = own(script, name)
    if type(default) ~= pref_kind(kind) then error("wrong type for the default of " .. name, 0) end
    preferences[key] = { script = script, name = name, kind = kind, label = label, tooltip = tooltip,
                         default = default, extra = table.pack(...) }
  end,
  read = function(script, name, kind)
    local key = own(script, name)
    pref_kind(kind)
    local text = host.read_preference(script, name)
    if text == nil and preferences[key] then return preferences[key].default end
    return (parse[kind] or tostring)(text or "")
  end,
  write = function(script, name, kind, value)
    local entry = preferences[own(script, name)]
    if type(value) ~= pref_kind(kind) or (kind == "integer" and not math.tointeger(value)) then
      error("wrong type for " .. name, 0)
    end
    if kind == "enum" and entry then
      local known = value == entry.default
      for _, choice in ipairs(entry.extra) do known = known or choice == value end
      if not known then error(value .. " is not a choice of " .. name, 0) end
    end
    host.write_preference(script, name, kind == "float" and ("%.17g"):format(value) or tostring(value))
  end,
  destroy = function(script, name) own(script, name) return host.write_preference(script, name) end,
  get_keys = host.preference_names,
}

dt.gettext = {
  gettext = function(text) return host.translate("", text) end,
  dgettext = host.translate, dcgettext = host.translate,
  ngettext = function(one, many, n) return host.translate("", one, many, n) end,
  dngettext = host.translate, dcngettext = host.translate,
  bindtextdomain = host.bind_domain,
}

-- surfaces that the fork has not mounted ------------------------------------

local function group(name, why)
  return setmetatable({}, { __index = function(_, key)
    unavailable(name .. "." .. tostring(key), why)
  end })
end
dt.ai = group("ai", "models have no registry and tensors no scripting service")
dt.password = group("password", "there is no credential store")
local needs_desktop = "it needs the desktop"
dt.new_widget = function() unavailable("new_widget", needs_desktop) end
dt.register_lib = function() unavailable("register_lib", needs_desktop) end
dt.register_guide = function() unavailable("register_guide", "composition guides are not mounted") end

-- desktop bindings build on these. they are not part of the interface.
dt.internal = { image = image, photographs = photographs, class = class, is = is, unavailable = unavailable }

package.loaded.darktable = dt
darktable = dt

return function(name, ...)
  local arguments = table.pack(...)
  if name == "collection-changed" then
    generation = generation + 1
    dt.trigger(name)
  elseif name == "darkroom-image-history-changed" then
    generation = generation + 1
    dt.trigger(name, image(arguments[1]))
  elseif name == "imported" then
    local films = {}
    for _, member in ipairs(photographs(arguments[1])) do
      dt.trigger("post-import-image", member)
      local film = member.film
      if film and not films[film.path] then
        films[film.path] = true
        dt.trigger("post-import-film", film)
      end
    end
  else dt.trigger(name, ...) end
end
