-- a scripted change and batch export that runs without a window
local dt = require "darktable"
local original, folder = ...
assert(dt.configuration.has_gui == false and dt.gui == nil)

local photo = dt.database.import(original)
assert(#dt.database == 1 and dt.database[1] == photo and photo.filename == "one.tif")
local version = photo:duplicate_with_history()
assert(#dt.database == 2 and version.group_leader == photo and #photo:get_group_members() == 2)

photo:change { { operation = "exposure", fields = { ev = 1 } } }
version:change { { operation = "exposure", fields = { ev = 1 } } }
assert(photo:history()[1].fields.ev == 1.0)
local stale = photo:pinned()
photo:change { { instance = photo:history()[1].instance, opacity = 1.0, fields = { ev = 1.0 } }, { operation = "velvia" } }
local lost = dt.request("change_edit", { image = stale, changes = { { operation = "exposure" } } })
assert(lost.status == "conflict", lost.message)
photo:change { { instance = photo:history()[2].instance, remove = true } }

photo.rating, version.rating = 5, -1
assert(photo.rating == 5 and version.rating == -1)
photo.title, photo.red = "coast", true
assert(photo.title == "coast" and photo.red and not photo.blue)
local tag = dt.tags.create("trip|coast")
tag:attach(photo)
version:attach_tag(tag)
assert(#tag == 2 and #dt.tags.find("trip|coast") == 2 and photo:get_tags()[1].name == "trip|coast")
photo.latitude = 12.5
photo.longitude = -3
assert(photo.latitude == 12.5 and photo.longitude == -3)
dt.metadata.register("batch", "state")
photo:set_metadata("batch", "state", "done")
assert(photo:get_metadata("batch", "state") == "done")
local style = photo:create_style("lift")
assert(#style == 1 and style[1].name == "exposure" and #dt.styles == 1)
version:reset()
style:apply(version)

local format = dt.new_format("tiff")
format.depth = "f32"
assert(format:write_image(photo, folder .. "/script-one.tif"))
local both = dt.command("export_images", { images = { photo, version }, out_dir = folder, format = "tiff",
                                           depth = "f32", pattern = "script-{version}" })
assert(both.items[1].file == "delivered" and both.items[2].file == "delivered")

for _, absent in ipairs { function() return photo.exif_lens end, function() photo:apply_sidecar("x") end,
                          function() dt.styles.import("x") end, function() return dt.password.get end,
                          function() dt.preferences.read("darktable", "x", "string") end } do
  local ok, why = pcall(absent)
  assert(not ok and tostring(why):find("unavailable"), tostring(why))
end
assert(select("#", ...) == 2)
