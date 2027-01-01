/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "catalog/map_regions.h"
#include "ops/spektrafilm/activation.h"
#include "ops/spektrafilm/pack.h"
#include "runtime/dispatch.h"
#include "runtime/photo.h"
#include "session/automation/handlers.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>

namespace dt::automation
{
namespace fs = std::filesystem;

const char *
outcome_name (outcome status)
{
  constexpr const char *names[]{ "completed", "invalid",  "unavailable",
                                 "conflict",  "canceled", "failed",
                                 "unknown" };
  return names[std::size_t (status)];
}

void
reject (const std::string &message)
{
  throw rejection (outcome::invalid, message);
}

std::optional<double>
number (const value &v)
{
  if (const auto *i = v.as<std::int64_t> ())
    return double (*i);
  if (const auto *x = v.as<double> ())
    return *x;
  return {};
}

int
get_int (const record &arguments, std::string_view name, int fallback,
         int minimum, int maximum)
{
  const auto *found = find<std::int64_t> (arguments, name);
  if (!found)
    return fallback;
  if (*found < minimum || *found > maximum)
    reject (std::string (name) + " must be between " + std::to_string (minimum)
            + " and " + std::to_string (maximum));
  return int (*found);
}

void
require_revision (const value &v, const version_info &version)
{
  if (const auto *fields = v.as<record> ())
    if (const auto *revision = find<std::int64_t> (*fields, "revision");
        revision && version.head != revision_id{ *revision })
      throw rejection (outcome::conflict,
                       "image " + std::to_string (version.id.value)
                           + " has another revision");
}

version_info
target (context &c, const value &v)
{
  const auto *fields = v.as<record> ();
  const auto *id
      = fields ? find<std::int64_t> (*fields, "id") : v.as<std::int64_t> ();
  if (!id)
    reject ("an image is a version ID or {id, revision}");
  const auto version = find_version (c.store, version_id{ *id });
  if (!version)
    reject ("no image " + std::to_string (*id));
  require_revision (v, *version);
  return *version;
}

version_info
image (context &c, const record &arguments)
{
  return target (c, arguments.at ("image"));
}

std::vector<version_info>
targets (context &c, const record &arguments)
{
  std::vector<version_info> result;
  const auto &items = *find<list> (arguments, "images");
  if (items.empty ())
    reject ("no images given");
  for (const auto &item : items)
    {
      const auto version = target (c, item);
      if (std::ranges::find (result, version.id, &version_info::id)
          == result.end ())
        result.push_back (version);
    }
  return result;
}

static std::vector<version_id>
_ids (std::span<const version_info> versions)
{
  std::vector<version_id> result;
  for (const auto &v : versions)
    result.push_back (v.id);
  return result;
}

static std::optional<live_document>
_live (context &c, version_id id)
{
  check_canceled (c.stop);
  auto live = c.options.live ? c.options.live (id) : std::nullopt;
  check_canceled (c.stop);
  return live;
}

void
require_closed (context &c, std::span<const version_info> versions)
{
  for (const auto &v : versions)
    if (_live (c, v.id))
      throw rejection (outcome::conflict, "image "
                                              + std::to_string (v.id.value)
                                              + " is open in the darkroom");
}

photo
capture (context &c, const version_info &version, original_bindings &originals,
         render_purpose purpose)
{
  if (const auto live = _live (c, version.id))
    {
      const auto &document = live->document;
      if (purpose == render_purpose::preview)
        return { version, document.editor.current (), document.resources };
      auto accepted = document.version ();
      if (document.unsaved ())
        accepted.head.reset ();
      return { accepted, document.editor.accepted (), document.resources };
    }
  if (!version.head)
    reject ("image " + std::to_string (version.id.value)
            + " has no saved edit");
  auto document = load_revision (c.store, *version.head, originals);
  return { version, std::move (document.root),
           std::move (document.resources) };
}

static value
_saved (version_id id, std::optional<revision_id> head)
{
  return record{ { "id", id.value },
                 { "revision",
                   head ? value (head->value) : value (nullptr) } };
}

static outcome
_conflict (version_id id, std::string &message)
{
  message
      = "image " + std::to_string (id.value) + " changed, nothing was saved";
  return outcome::conflict;
}

value
describe (const style_change::refusal &refused)
{
  return record{ { "id", refused.target.id.value },
                 { "reason", explain (refused.reason) } };
}

reply
save_all (context &c, const std::vector<photo> &photos)
{
  catalog_write tx (c.store);
  catalog_change notice;
  list heads;
  reply result;
  for (const auto &item : photos)
    {
      auto available = item.resources;
      available.originals.try_emplace (item.root->source);
      const auto head = save_revision (tx, item.version, item.root, available);
      if (!head)
        {
          result.status = _conflict (item.version.id, result.message);
          return result;
        }
      heads.push_back (_saved (item.version.id, head));
      notice.versions.push_back (item.version.id);
    }
  tx.commit ();
  c.events.publish (std::move (notice));
  result.body = record{ { "images", std::move (heads) } };
  return result;
}

namespace
{
constexpr const char *colors[]{ "red", "yellow", "green", "blue", "purple" };

int
color_index (const record &arguments)
{
  const auto name = get<std::string> (arguments, "color");
  const auto it = std::ranges::find (colors, std::string_view (name));
  if (it == std::end (colors))
    reject ("color must be red, yellow, green, blue or purple");
  return it - colors;
}

value
strings (const auto &items)
{
  list result;
  for (const auto &item : items)
    result.push_back (std::string (item));
  return result;
}

record
describe_photo (context &c, version_id id)
{
  const auto item = read_item (c.store, id);
  record fields{ { "id", id.value },
                 { "rating", std::int64_t (item.facts.rating) },
                 { "rejected", item.facts.rejected },
                 { "tags", strings (item.facts.tags) } };
  fields.emplace ("revision", item.version.head
                                  ? value (item.version.head->value)
                                  : value (nullptr));
  std::vector<const char *> labels;
  for (const auto label : item.facts.labels)
    labels.push_back (colors[label]);
  fields.emplace ("colors", strings (labels));
  record metadata;
  for (const auto &[key, text] : item.source_metadata)
    metadata.insert_or_assign (key, text);
  for (const auto &[key, text] : item.facts.metadata)
    metadata.insert_or_assign (key, text);
  fields.emplace ("metadata", std::move (metadata));
  list paths;
  for (const auto &place : source_locations (c.store, item.version.source))
    if (!place.offline)
      paths.push_back (place.path.string ());
  if (const auto location = version_location (c.store, item.version.id))
    fields.emplace ("path", location->string ());
  fields.emplace ("paths", std::move (paths));
  return fields;
}

std::vector<version_id>
listed (context &c, const browse_query &query)
{
  browse_session all;
  all.refresh (c.store, query);
  std::vector<version_id> ids;
  for (const auto &row : all.page (0, all.size ()).rows)
    ids.push_back (row.id);
  return ids;
}

fs::path
folder_of (const record &photo)
{
  const auto *path = find<std::string> (photo, "path");
  return path ? fs::path (*path).parent_path () : fs::path{};
}

step
list_images (context &c, const record &a)
{
  browse_query query;
  query.minimum_rating = get_int (a, "rating", 0, 0, 5);
  query.tag = get<std::string> (a, "tag");
  if (a.contains ("color"))
    query.label = color_index (a);
  auto ids = listed (c, query);
  if (get (a, "collection", false) && c.options.collection)
    {
      std::vector<version_id> shown;
      for (const auto &row :
           c.options.collection->page (0, c.options.collection->size ()).rows)
        if (std::ranges::find (ids, row.id) != ids.end ())
          shown.push_back (row.id);
      ids = std::move (shown);
    }
  const auto folder = get<std::string> (a, "folder"),
             film = get<std::string> (a, "film_roll");
  const auto *rejected = find<bool> (a, "rejected");
  const auto limit = std::size_t (
      get_int (a, "limit", 0, 0, std::numeric_limits<int>::max ()));
  std::int64_t total = 0;
  list images;
  for (const auto id : ids)
    {
      auto photo = describe_photo (c, id);
      if (rejected && *photo["rejected"].as<bool> () != *rejected)
        continue;
      const auto place = folder_of (photo).string ();
      if ((!film.empty () && place != film)
          || place.find (folder) == place.npos)
        continue;
      ++total;
      if (!limit || images.size () < limit)
        images.push_back (std::move (photo));
    }
  return reply{ .body = record{ { "total", total },
                                { "images", std::move (images) } } };
}

step
get_image (context &c, const record &a)
{
  return reply{ .body = describe_photo (c, image (c, a).id) };
}

step
list_film_rolls (context &c, const record &)
{
  std::map<std::string, std::int64_t> folders;
  for (const auto id : listed (c, {}))
    if (const auto place = folder_of (describe_photo (c, id)); !place.empty ())
      ++folders[place.string ()];
  list rolls;
  for (const auto &[folder, count] : folders)
    rolls.push_back (
        record{ { "folder", folder },
                { "name", fs::path (folder).filename ().string () },
                { "images", count } });
  return reply{ .body = std::move (rolls) };
}

step
list_tags (context &c, const record &)
{
  std::map<std::string, std::int64_t> tags;
  for (const auto id : listed (c, {}))
    for (const auto &tag : read_facts (c.store, id).tags)
      ++tags[tag];
  list result;
  for (const auto &[name, count] : tags)
    result.push_back (record{ { "name", name }, { "images", count } });
  return reply{ .body = std::move (result) };
}

reply
changed (const facts_change &change)
{
  list ids;
  for (const auto &[id, unused] : change.versions)
    ids.push_back (id.value);
  return { .body = record{ { "changed", std::move (ids) },
                           { "originals", change.sources.size () } } };
}

step
set_rating (context &c, const record &a)
{
  const auto ids = _ids (targets (c, a));
  const auto *rating = find<std::int64_t> (a, "rating");
  const auto *reject_flag = find<bool> (a, "reject");
  if (!rating && !reject_flag)
    reject ("give a rating or reject");
  facts_patch patch;
  if (rating)
    patch.rating = get_int (a, "rating", 0, 0, 5);
  // stars recover a rejected photograph, a rejection keeps its stars
  patch.rejected = reject_flag ? *reject_flag : false;
  return changed (change_facts (c.store, c.events, ids, patch));
}

step
set_color_label (context &c, const record &a)
{
  const auto ids = _ids (targets (c, a));
  const auto label = color_index (a);
  const auto toggle = get (a, "toggle", false), on = get (a, "on", true);
  facts_change change;
  catalog_change notice;
  catalog_write tx (c.store);
  for (const auto id : ids)
    {
      const bool present = read_facts (c.store, id).labels.contains (label);
      catalog_detail::change_version (
          tx, id, { .labels = { { label, toggle ? !present : on } } }, change);
      if (change.versions.contains (id))
        notice.versions.push_back (id);
    }
  tx.commit ();
  if (!notice.versions.empty ())
    c.events.publish (std::move (notice));
  return changed (change);
}

step
set_tags (context &c, const record &a)
{
  const auto ids = _ids (targets (c, a));
  facts_patch patch;
  for (const auto &[key, attach] :
       { std::pair{ "detach", false }, std::pair{ "attach", true } })
    for (const auto &tag : get<list> (a, key))
      {
        const auto &name = *tag.as<std::string> ();
        if (name.empty () || name.find ('\0') != name.npos)
          reject ("invalid tag name");
        patch.tags[name] = attach;
      }
  if (patch.tags.empty ())
    reject ("no tags given");
  return changed (change_facts (c.store, c.events, ids, patch));
}

step
set_metadata (context &c, const record &a)
{
  const auto ids = _ids (targets (c, a));
  facts_patch patch;
  for (const auto &[key, v] : *find<record> (a, "fields"))
    {
      if (key == "gps" || key == "capture_time")
        reject ("use set_location for " + key);
      const auto *text = v.as<std::string> ();
      if (!text && !v.as<std::nullptr_t> ())
        reject ("metadata values are text, or null to remove them");
      patch.metadata[key] = text ? std::optional (*text) : std::nullopt;
    }
  if (patch.metadata.empty ())
    reject ("no metadata given");
  return changed (change_facts (c.store, c.events, ids, patch));
}

step
set_location (context &c, const record &a)
{
  const auto versions = targets (c, a);
  const auto coordinate = [&] (const char *name) -> std::optional<double>
    {
      const auto it = a.find (name);
      return it == a.end () ? std::nullopt : number (it->second);
    };
  const auto latitude = coordinate ("latitude"),
             longitude = coordinate ("longitude");
  if (latitude.has_value () != longitude.has_value ())
    reject ("give both latitude and longitude");
  const auto *time = find<std::string> (a, "capture_time");
  const bool clear = get (a, "clear", false);
  if ((!latitude && !time && !clear) || (latitude && clear))
    reject ("give coordinates, clear, or a capture time");
  const auto photos = geo::read_photos (c.store);
  geo::edits edits;
  for (const auto &v : versions)
    {
      const auto before = photos.at (v.id);
      auto after = before;
      if (clear)
        after.gps.reset ();
      if (latitude)
        after.gps
            = geo::point{ *latitude, *longitude, coordinate ("elevation") };
      // reject what the catalog could not read back
      if (after.gps)
        after.gps = geo::parse_point (geo::encode (*after.gps));
      if (time)
        after.capture_time = *time;
      edits.emplace (v.id,
                     facts_change::delta<geo::observation>{ before, after });
    }
  return changed (geo::apply (c.store, c.events, edits));
}

step
duplicate_version (context &c, const record &a)
{
  const auto source = image (c, a);
  const auto id = dt::duplicate_version (c.store, c.events, source.id,
                                         get (a, "with_edit", true));
  return reply{ .body = _saved (id, find_version (c.store, id)->head) };
}

step
remove_version (context &c, const record &a)
{
  const auto version = image (c, a);
  require_closed (c, { &version, 1 });
  if (!dt::remove_version (c.store, c.events, version.id))
    throw rejection (outcome::conflict, "the image was already removed");
  return reply{ .body = record{ { "id", version.id.value } } };
}

step
file_command (context &c, const record &a, file_operation operation)
{
  const auto version = image (c, a);
  const auto *from = find<std::string> (a, "from");
  const fs::path source
      = from ? fs::path (*from)
             : version_location (c.store, version.id).value_or (fs::path{});
  if (source.empty ())
    reject ("the original has no location");
  fs::path to = *find<std::string> (a, "to");
  if (fs::is_directory (to))
    to /= source.filename ();
  const auto intent
      = plan_file_op (c.store, version.source, operation, source, to);
  // files may have changed even if the operation failed. only the check
  // decides.
  const auto settle
      = [=] (context &now, bool canceled, const std::string &error)
    {
      const auto state = reconcile_file_op (now.store, now.events, intent.id);
      reply r{ .body = record{ { "id", version.id.value },
                               { "path", intent.to.string () } },
               .message = error };
      switch (state)
        {
        case file_state::complete:
          r.message.clear ();
          break;
        case file_state::copied:
          r.message = "copied, the original file was kept";
          break;
        case file_state::unchanged:
          r.status = canceled ? outcome::canceled : outcome::failed;
          break;
        case file_state::conflict:
          r.status = outcome::conflict;
          break;
        case file_state::absent:
          r.status = outcome::unknown;
          break;
        }
      return r;
    };
  return work{ [=] (std::stop_token stop) -> finish
                 {
                   std::string error;
                   try
                     {
                       apply_file_op (intent, stop);
                     }
                   catch (const std::exception &e)
                     {
                       error = e.what ();
                     }
                   return [=] (context &now)
                     { return settle (now, stop.stop_requested (), error); };
                 },
               [=] (context &now) { return settle (now, true, "canceled"); } };
}

step
move_file (context &c, const record &a)
{
  return file_command (c, a, file_operation::move);
}
step
copy_file (context &c, const record &a)
{
  return file_command (c, a, file_operation::copy);
}

step
list_modules (context &, const record &)
{
  list modules;
  for (const auto *spec : operations ())
    modules.push_back (
        record{ { "operation", spec->name }, { "label", spec->label } });
  return reply{ .body = std::move (modules) };
}

step
module_schema (context &, const record &a)
{
  return reply{ .body
                = operation_schema (*find<std::string> (a, "operation")) };
}

step
encode_params (context &, const record &a)
{
  const auto name = *find<std::string> (a, "operation");
  const auto params
      = patch (default_settings (name), get<record> (a, "fields"));
  return reply{ .body = record{ { "operation", name },
                                { "fields", describe (params) } } };
}

step
get_history (context &c, const record &a)
{
  const auto version = image (c, a);
  original_bindings originals;
  const auto live = _live (c, version.id);
  // an offline original does not hide its edit
  std::optional<valid_edit> root;
  if (live)
    root = live->document.editor.current ();
  else if (version.head)
    root = load_owned_revision (c.store, *version.head).root;
  list stack;
  if (root)
    for (const auto &item : (*root)->stack)
      stack.push_back (describe (item));
  auto body = *_saved (version.id, version.head).as<record> ();
  body.emplace ("stack", std::move (stack));
  body.emplace ("unsaved", live && live->document.dirty ());
  return reply{ .body = std::move (body) };
}

void
_require_current (const version_info &expected,
                  const std::optional<version_info> &current)
{
  if (!current || current->head != expected.head
      || current->source != expected.source)
    {
      std::string message;
      const auto status = _conflict (expected.id, message);
      throw rejection (status, message);
    }
}

reply
_saved_edit (const version_info &before,
             const std::optional<version_info> &after)
{
  reply result;
  if (!after)
    result.status = _conflict (before.id, result.message);
  else if (after->id != before.id)
    {
      result.status = outcome::conflict;
      result.message = "image " + std::to_string (before.id.value)
                       + " changed, the edit was saved as image "
                       + std::to_string (after->id.value);
    }
  const auto &image = after ? *after : before;
  result.body = record{ { "image", _saved (image.id, image.head) },
                        { "changed", image.head != before.head } };
  return result;
}

reply
_save_edit (context &c, document_session &document)
{
  const auto before = document.version ();
  const bool done = document.save (c.store, c.events);
  auto result = _saved_edit (before, document.version ());
  if (!done)
    result.status = _conflict (before.id, result.message);
  return result;
}

work
_prepare_edit (document_data data, valid_edit next, bool decode,
               std::optional<std::string> film)
{
  return work{
    [data = std::move (data), next, decode,
     film = std::move (film)] (std::stop_token stop) mutable -> finish
      {
        check_canceled (stop);
        if (decode)
          {
            const auto decoded = decode_original (*next, data.resources);
            check_canceled (stop);
            if (!matches (*next, decoded))
              reject ("the original does not match this edit");
            checked (
                check_frame (next, geometry_of (original_frame (decoded))));
          }
        if (film)
          if (auto pack = ops::film::default_pack (*film))
            {
              next = ops::film::bind_pack (*data.root, next, *pack);
              data.resources.assets.emplace (pack->file.id (), pack->file);
            }
        check_canceled (stop);
        return [data = std::move (data), next] (context &now) mutable
          {
            require_closed (now, { &data.version, 1 });
            // unchanged edits skip the conditional write in document.save()
            _require_current (data.version,
                              find_version (now.store, data.version.id));
            document_session document (std::move (data));
            document.editor.apply (next);
            return _save_edit (now, document);
          };
      }
  };
}

step
change_edit (context &c, const record &a)
{
  const auto version = image (c, a);
  const auto &changes = *find<list> (a, "changes");
  auto live = _live (c, version.id);
  if (!live && !version.head)
    reject ("the image has no saved edit, use reset_history first");
  if (live && live->document.editor.dragging ())
    throw rejection (outcome::conflict, "a control is being dragged");

  if (live && live->saving)
    return await (live->save (),
                  [a, version, session = live->document.editor.id ()] (
                      context &now, const auto &answer) -> step
                    {
                      check_canceled (now.stop);
                      const auto &saved = answer.get ();
                      auto bound = saved && saved->id == version.id
                                       ? _live (now, version.id)
                                       : std::nullopt;
                      if (!bound || bound->document.editor.id () != session)
                        throw rejection (outcome::conflict,
                                         "the active image changed");
                      return change_edit (now, a);
                    });

  // validate the whole list first, so a late error leaves the visible edit
  // alone. a closed document only publishes the final state, allowing repairs
  // to a revision that predates frame admission
  auto stored = live ? std::nullopt
                     : std::optional (read_document (c.store, version.id));
  _require_current (version,
                    live ? live->document.version () : stored->version);
  const auto *editor = live ? &live->document.editor : nullptr;
  const auto before = editor ? editor->accepted () : stored->root;
  edit_session scratch (before);
  if (editor)
    if (const auto &frame = editor->frame ())
      {
        scratch.bind_frame (*frame);
        scratch.rejected_frame = [] (const char *reason) { reject (reason); };
      }
  edit_events unheard;
  edit_actions actions (scratch, unheard);
  actions.automatic_names = preset_naming (c.store);
  change (scratch, actions, changes, editor);
  const auto next = scratch.current ();
  bool decode = false;
  if (!scratch.frame () && requires_frame (next))
    {
      const auto original = imported_geometry (
          read_metadata (c.store, next->source), next->input.kind);
      if (!original.bounds.width && stored
          && stored->resources.originals.at (version.source))
        decode = true;
      else
        checked (check_frame (next, original));
    }
  if (live)
    {
      if (live->actions.send (editor->id (), apply_revision{ before, next })
          == action_result::rejected)
        reject ("the edit does not accept this change");
      if (live->save)
        return await (live->save (), [version] (context &, const auto &answer)
                        { return _saved_edit (version, answer.get ()); });
      return _save_edit (c, live->document);
    }
  std::optional<std::string> film;
  if (std::ranges::any_of (
          next->stack, [&] (const instance &item)
            { return ops::film::needs_pack (*before, item); }))
    film = saved_settings (c.store, "workflow")["asset"];
  if (decode || film)
    return _prepare_edit (std::move (*stored), next, decode, std::move (film));
  document_session document (std::move (*stored));
  document.editor.apply (next);
  return _save_edit (c, document);
}

step
list_styles (context &c, const record &a)
{
  const auto filter = get<std::string> (a, "filter");
  const auto limit = std::size_t (
      get_int (a, "limit", 0, 0, std::numeric_limits<int>::max ()));
  auto names = style_names (c.store);
  std::erase_if (names, [&] (const std::string &name)
                   { return name.find (filter) == name.npos; });
  const auto total = names.size ();
  if (limit && total > limit)
    names.resize (limit);
  return reply{ .body = record{ { "total", total },
                                { "styles", strings (names) } } };
}

step
get_style (context &c, const record &a)
{
  const auto name = *find<std::string> (a, "name");
  list stack;
  for (const auto &item : load_style (c.store, name).fragment->stack)
    stack.push_back (describe (item));
  return reply{ .body
                = record{ { "name", name }, { "stack", std::move (stack) } } };
}

void
require_unused (context &c, const std::string &name)
{
  if (name.empty ())
    reject ("a style needs a name");
  const auto names = style_names (c.store);
  if (std::ranges::find (names, name) != names.end ())
    reject ("style " + name + " already exists");
}

step
save_style (context &c, const record &a)
{
  const auto name = *find<std::string> (a, "name");
  require_unused (c, name);
  const auto version = image (c, a);
  if (!version.head)
    reject ("the image has no saved edit");
  const auto document = load_owned_revision (c.store, *version.head);
  const auto fragment = detach (document.root);
  if (!fragment)
    reject ("the edit refers to the steps before rgb");
  if ((*fragment)->stack.empty ())
    reject ("the edit has nothing to save as a style");
  dt::save_style (c.store, name, *fragment, document.resources);
  return reply{ .body = record{ { "name", name } } };
}

step
copy_style (context &c, const record &a)
{
  const auto name = *find<std::string> (a, "name"),
             copy = *find<std::string> (a, "new_name");
  require_unused (c, copy);
  const auto style = load_style (c.store, name);
  dt::save_style (c.store, copy, style.fragment, style.resources);
  return reply{ .body = record{ { "name", copy } } };
}

step
delete_style (context &c, const record &a)
{
  const auto name = *find<std::string> (a, "name");
  if (!remove_style (c.store, name))
    reject ("no style " + name);
  return reply{ .body = record{ { "name", name } } };
}

step
list_deliveries (context &c, const record &)
{
  list result;
  for (const auto &item : unresolved_handoffs (c.store))
    result.push_back (record{
        { "key", item.request.key },
        { "destination", item.request.destination },
        { "status", item.status == handoff_status::undelivered ? "undelivered"
                                                               : "unknown" },
        { "attempt", std::int64_t (item.attempt) } });
  return reply{ .body = std::move (result) };
}

struct entry
{
  command spec;
  handler run = nullptr;
};

const std::vector<entry> &
table ()
{
  using enum argument;
  static const parameter one{ "image", image, "the image to act on", true },
      many{ "images", images, "the images to act on, all or none change",
            true },
      any{ "photo", photo,
           "a catalog image, or the path of an original to use without "
           "importing it",
           true },
      stack{ "changes", objects,
             "in order. {operation, fields?, enabled?, opacity?, name?, "
             "before?} adds"
             " an instance, {instance, fields?, enabled?, opacity?, before?, "
             "remove?} changes one."
             " module_schema lists fields, get_history lists instances" },
      width{ "width", integer, "maximum width in pixels, 0 for no limit" },
      height{ "height", integer, "maximum height in pixels, 0 for no limit" },
      upto{ "history_end", integer,
            "use only this many instances from the start of the stack" },
      scene{ "disable_tone_mappers", boolean, "bypass tone mapping" };
  auto required = stack;
  required.required = true;
  static const std::vector<entry> commands{
    { { "list_modules", "the image operations of this build", {} },
      list_modules },
    { { "module_schema",
        "the fields of an operation with type, default, range and choices",
        { { "operation", text, "operation name", true } } },
      module_schema },
    { { "encode_params",
        "check fields against an operation and return its complete settings",
        { { "operation", text, "operation name", true },
          { "fields", object, "field name to value" } } },
      encode_params },
    { { "decode_params",
        "decode a binary parameter blob",
        {},
        false,
        "edits store named fields, read them with get_history" } },
    { { "render",
        "develop an image with temporary changes and return a PNG preview, "
        "saving nothing",
        { any,
          width,
          height,
          stack,
          upto,
          scene,
          { "upscale", boolean, "allow enlargement" } } },
      render },
    { { "image_stats",
        "statistics per output channel of a developed preview, in encoded "
        "sRGB",
        { any, width, height, stack, upto, scene } },
      image_stats },
    { { "import_images",
        "add files or folders to the catalog in place",
        { { "paths", texts, "files and folders", true },
          { "recursive", boolean, "include subfolders" },
          { "ignore_jpeg", boolean, "skip JPEG files in folders" } },
        true },
      import_images },
    { { "list_film_rolls",
        "the folders of imported originals with their image counts",
        {} },
      list_film_rolls },
    { { "list_images",
        "images with their rating, labels, tags, metadata and revision",
        { { "limit", integer, "maximum images to return" },
          { "film_roll", text, "exact folder" },
          { "folder", text, "part of the folder path" },
          { "rating", integer, "minimum stars" },
          { "color", text, "red, yellow, green, blue or purple" },
          { "rejected", boolean, "only rejected or only kept images" },
          { "tag", text, "exact tag name" },
          { "collection", boolean,
            "only images in the desktop's current filter" } } },
      list_images },
    { { "get_image", "the catalog facts of one image", { one } }, get_image },
    { { "get_metadata",
        "catalog facts with the camera and sensor data of the original",
        { one } },
      get_metadata },
    { { "get_history",
        "the operation instances of an edit in processing order",
        { one } },
      get_history },
    { { "change_edit",
        "change an edit in one undo step and save it as a new revision",
        { one, required },
        true },
      change_edit },
    { { "reset_history",
        "return edits to the state they have on import",
        { many },
        true },
      reset_history },
    { { "list_styles",
        "saved style names",
        { { "filter", text, "part of the name" },
          { "limit", integer, "maximum names" } } },
      list_styles },
    { { "get_style",
        "the operation instances of a style",
        { { "name", text, "style name", true } } },
      get_style },
    { { "apply_style",
        "append a style to edits, or replace them",
        { { "name", text, "style name", true },
          many,
          { "overwrite", boolean, "start from the state on import" } },
        true },
      apply_style },
    { { "save_style",
        "save an edit as a new style",
        { { "name", text, "new name", true }, one },
        true },
      save_style },
    { { "copy_style",
        "copy a style",
        { { "name", text, "style name", true },
          { "new_name", text, "new name", true } },
        true },
      copy_style },
    { { "delete_style",
        "delete a style. edits that used it are unaffected",
        { { "name", text, "style name", true } },
        true },
      delete_style },
    { { "import_style",
        "import a style file",
        {},
        true,
        "there is no style file format yet" } },
    { { "export_style",
        "write a style file",
        {},
        false,
        "there is no style file format yet" } },
    { { "set_rating",
        "set stars, which clears a rejection, or set the reject flag",
        { many,
          { "rating", integer, "0 to 5" },
          { "reject", boolean, "the reject flag" } },
        true },
      set_rating },
    { { "set_color_label",
        "set, clear or toggle a color label",
        { many,
          { "color", text, "red, yellow, green, blue or purple", true },
          { "on", boolean, "false clears the label" },
          { "toggle", boolean, "flip the label of each image" } },
        true },
      set_color_label },
    { { "list_tags", "attached tags with their image counts", {} },
      list_tags },
    { { "set_tags",
        "attach and detach tags by name",
        { many,
          { "attach", texts, "tag names" },
          { "detach", texts, "tag names" } },
        true },
      set_tags },
    { { "set_metadata",
        "set text metadata such as title, description, artist or copyright",
        { many,
          { "fields", object, "name to text, or null to remove", true } },
        true },
      set_metadata },
    { { "set_location",
        "set the position or capture time",
        { many,
          { "latitude", number, "degrees north" },
          { "longitude", number, "degrees east" },
          { "elevation", number, "meters" },
          { "clear", boolean, "remove the position" },
          { "capture_time", text, "ISO 8601" } },
        true },
      set_location },
    { { "duplicate_version",
        "add a version of the same original",
        { one, { "with_edit", boolean, "false starts without an edit" } },
        true },
      duplicate_version },
    { { "remove_version",
        "remove an image from the catalog and keep its file",
        { one },
        true },
      remove_version },
    { { "move_file",
        "move an original on disk and in the catalog",
        { one,
          { "to", text, "new path or existing folder", true },
          { "from", text, "which location to move" } },
        true },
      move_file },
    { { "copy_file",
        "copy an original and record the new location",
        { one,
          { "to", text, "new path or existing folder", true },
          { "from", text, "which location to copy" } },
        true },
      copy_file },
    { { "export_images",
        "develop images and write files, or hand them to a destination",
        { many,
          { "out_path", text,
            "file name for a single image, the extension selects the format" },
          { "out_dir", text,
            "existing folder. without it files go to darktable_exported "
            "beside each original" },
          { "pattern", text, "file name built from {name} and {version}" },
          { "format", text,
            "tiff, png, jpeg, ppm, pfm, pdf, jxl, heif, webp, exr, j2k, avif, "
            "xcf or copy" },
          { "depth", text, "u8, u10, u12, u16, f16 or f32" },
          { "quality", integer, "lossy encoder quality" },
          { "compression", integer, "encoder effort or compression level" },
          width,
          height,
          { "upscale", boolean, "allow enlargement" },
          { "replace", boolean,
            "replace existing exports instead of skipping them" },
          { "metadata", texts, "metadata names to include" },
          { "destination", text, "registered receiver of the exported files" },
          { "key", text,
            "name of this delivery. repeating a key never sends an image "
            "twice" } },
        true },
      export_images },
    { { "list_deliveries",
        "handoffs that were refused or never confirmed",
        {} },
      list_deliveries },
    { { "get_conf",
        "read a configuration setting",
        {},
        false,
        "preferences are owned by the desktop application" } },
    { { "list_conf",
        "list configuration settings",
        {},
        false,
        "preferences are owned by the desktop application" } }
  };
  return commands;
}

bool
matches (const value &v, argument type)
{
  const auto all = [&] (auto test)
    {
      const auto *items = v.as<list> ();
      return items && std::ranges::all_of (*items, test);
    };
  const auto one = [] (const value &x)
    { return x.as<std::int64_t> () || x.as<record> (); };
  switch (type)
    {
    case argument::boolean:
      return v.as<bool> ();
    case argument::integer:
      return v.as<std::int64_t> ();
    case argument::number:
      return number (v).has_value ();
    case argument::text:
      return v.as<std::string> ();
    case argument::texts:
      return all ([] (const value &x) { return x.as<std::string> (); });
    case argument::object:
      return v.as<record> () || (v.as<list> () && v.as<list> ()->empty ());
    case argument::objects:
      return all ([] (const value &x) { return x.as<record> (); });
    case argument::image:
      return one (v);
    case argument::images:
      return all (one);
    case argument::photo:
      return one (v) || v.as<std::string> ();
    }
  return false;
}

step
guarded (auto run)
{
  try
    {
      return run ();
    }
  catch (const rejection &e)
    {
      return reply{ e.status, {}, e.what () };
    }
  catch (const job_canceled &)
    {
      return reply{ outcome::canceled, {}, "canceled" };
    }
  catch (const std::invalid_argument &e)
    {
      return reply{ outcome::invalid, {}, e.what () };
    }
  catch (const std::exception &e)
    {
      return reply{ outcome::failed, {}, e.what () };
    }
}
}

std::vector<command>
commands ()
{
  std::vector<command> result;
  for (const auto &item : table ())
    result.push_back (item.spec);
  return result;
}

struct command_service::core
{
  struct request
  {
    std::string name;
    record arguments;
    receiver receive;
    std::stop_token stop;
  };
  struct running
  {
    std::variant<job<finish>, pending> task;
    request call;
    finish canceled;

    bool
    ready () const
    {
      if (const auto *pause = std::get_if<pending> (&task))
        return pause->ready ();
      const auto status = std::get<job<finish>> (task).status ();
      return status != job_status::accepted && status != job_status::running;
    }
  };

  struct mailbox
  {
    std::mutex mutex;
    std::deque<turn> messages;
    std::atomic<std::uint64_t> sequence{};
    std::function<void ()> wake;

    std::size_t
    size ()
    {
      std::lock_guard lock (mutex);
      return messages.size ();
    }

    // only process the current turn. never hold the queue while running a
    // receiver, which may itself run a blocking command
    void
    dispatch ()
    {
      for (auto count = size (); count; --count)
        {
          turn next;
          {
            std::lock_guard lock (mutex);
            if (messages.empty ())
              break;
            next = std::move (messages.front ());
            messages.pop_front ();
          }
          next ();
        }
    }

    void
    signal ()
    {
      ++sequence;
      sequence.notify_all ();
      if (wake)
        wake ();
    }
  };

  using listener = std::function<void (const std::string &, const reply &)>;
  catalog_store &store;
  edit_events &events;
  work_queue &workers;
  service_options options;
  destination_registry destinations;
  std::shared_ptr<const listener> observer;
  std::deque<request> waiting;
  std::vector<running> active;
  std::size_t outstanding = 0;
  // a worker can be finished while its owner still has a commit to make
  std::stop_source generation;
  std::shared_ptr<mailbox> inbox = std::make_shared<mailbox> ();

  core (catalog_store &store, edit_events &events, work_queue &workers,
        service_options settings)
      : store (store), events (events), workers (workers),
        options (std::move (settings))
  {
    inbox->wake = options.wake;
    if (!options.execution)
      options.execution = std::make_shared<render_dispatch> ();
  }

  void
  answer (request &call, const reply &result)
  {
    call.receive (result);
    if (auto notify = observer)
      (*notify) (call.name, result);
    --outstanding;
  }

  void advance (request call, step next);
  void settle (running item);
  void start (request call);
  void drain ();
  bool poll ();
  void run_until (const std::function<bool ()> &done);

  void
  cancel (bool closing)
  {
    if (!generation.request_stop ())
      return;
    if (!closing)
      generation = std::stop_source{};
    for (const auto &item : active)
      if (const auto *task = std::get_if<job<finish>> (&item.task))
        task->cancel ();
  }
};

void
command_service::core::settle (running item)
{
  context now{ store, events, options, destinations, item.call.stop };
  auto result = guarded (
      [&] () -> step
        {
          if (auto *pause = std::get_if<pending> (&item.task))
            return pause->resume (now);
          finish complete;
          try
            {
              complete = std::get<job<finish>> (item.task).get ();
            }
          catch (const job_canceled &)
            {
              if (!item.canceled)
                throw;
              return item.canceled (now);
            }
          if (!item.canceled)
            check_canceled (now.stop);
          return complete (now);
        });
  advance (std::move (item.call), std::move (result));
}

void
command_service::core::advance (request call, step next)
{
  if (auto *result = std::get_if<reply> (&next))
    return answer (call, *result);
  if (auto *pause = std::get_if<pending> (&next))
    {
      active.push_back ({ std::move (*pause), std::move (call), {} });
      return;
    }
  auto &task = *std::get_if<work> (&next);
  if (!call.stop.stop_requested ())
    if (auto running = workers.submit (std::move (task.run),
                                       [queue = inbox] { queue->signal (); }))
      {
        active.push_back ({ std::move (*running), std::move (call),
                            std::move (task.canceled) });
        return;
      }
  if (!task.canceled)
    return answer (call, { outcome::canceled, {}, "canceled" });
  context now{ store, events, options, destinations, call.stop };
  auto result = guarded ([&] { return task.canceled (now); });
  advance (std::move (call), std::move (result));
}

void
command_service::core::start (request call)
{
  auto result = guarded (
      [&] () -> step
        {
          check_canceled (call.stop);
          const auto &entries = table ();
          const auto found = std::ranges::find (
              entries, call.name,
              [] (const entry &e) { return std::string_view (e.spec.name); });
          if (found == entries.end ())
            reject ("no command " + call.name);
          const auto &spec = found->spec;
          if (spec.unavailable)
            throw rejection (outcome::unavailable, call.name
                                                       + " is unavailable - "
                                                       + spec.unavailable);
          if (spec.writes && options.read_only)
            throw rejection (outcome::invalid,
                             call.name + " needs a writable catalog");
          std::erase_if (
              call.arguments, [] (const auto &item)
                { return item.second.template as<std::nullptr_t> (); });
          for (const auto &[name, v] : call.arguments)
            {
              const auto known = std::ranges::find (
                  spec.parameters, name, [] (const parameter &p)
                    { return std::string_view (p.name); });
              if (known == spec.parameters.end ())
                reject (call.name + " has no argument " + name);
              if (!matches (v, known->type))
                reject ("wrong type for " + name);
            }
          for (const auto &p : spec.parameters)
            if (p.required && !call.arguments.contains (p.name))
              reject (call.name + " requires " + p.name);

          context now{ store, events, options, destinations, call.stop };
          return found->run (now, call.arguments);
        });
  advance (std::move (call), std::move (result));
}

void
command_service::core::drain ()
{
  while (!waiting.empty () && !events.publishing ())
    {
      auto call = std::move (waiting.front ());
      waiting.pop_front ();
      start (std::move (call));
    }
}

bool
command_service::core::poll ()
{
  if (events.publishing ())
    {
      if (options.wake
          && (!waiting.empty () || inbox->size ()
              || std::ranges::any_of (active, &running::ready)))
        events.wake_after_publication (options.wake);
      return outstanding != 0;
    }
  inbox->dispatch ();
  for (;;)
    {
      auto item = std::ranges::find_if (active, &running::ready);
      if (item == active.end ())
        break;
      // an answer can submit, cancel or poll other requests
      auto done = std::move (*item);
      active.erase (item);
      settle (std::move (done));
    }
  drain ();
  return outstanding != 0;
}

command_service::command_service (catalog_store &store, edit_events &events,
                                  work_queue &queue, service_options settings)
    : data (
          std::make_shared<core> (store, events, queue, std::move (settings)))
{
}

command_service::~command_service ()
{
  stop ();
  for (auto &call : std::exchange (data->waiting, {}))
    data->answer (call, { outcome::canceled, {}, "canceled" });
  while (!data->active.empty ())
    {
      auto item = std::move (data->active.front ());
      data->active.erase (data->active.begin ());
      data->settle (std::move (item));
    }
  data->observer.reset ();
}

void
command_service::submit (std::string name, record arguments, receiver receive)
{
  const auto owner = data;
  core::request call{ std::move (name), std::move (arguments),
                      std::move (receive), owner->generation.get_token () };
  if (call.stop.stop_requested ())
    {
      ++owner->outstanding;
      return owner->answer (call, { outcome::canceled, {}, "canceled" });
    }
  // a failed wake registration must leave no request to run later
  if (owner->events.publishing () && owner->waiting.empty ()
      && owner->options.wake)
    owner->events.wake_after_publication (owner->options.wake);
  owner->waiting.push_back (std::move (call));
  ++owner->outstanding;
  owner->drain ();
}

bool
command_service::poll ()
{
  const auto owner = data;
  return owner->poll ();
}

reply
command_service::run (std::string name, record arguments)
{
  const auto owner = data;
  if (owner->events.publishing ())
    throw std::logic_error ("an event receiver must submit its request");
  auto result = std::make_shared<std::optional<reply>> ();
  submit (std::move (name), std::move (arguments),
          [=] (const reply &r) { *result = r; });
  owner->run_until ([&] { return result->has_value (); });
  return std::move (**result);
}

command_service::sender
command_service::remote () const
{
  return [queue = data->inbox] (turn next)
    {
      {
        std::lock_guard lock (queue->mutex);
        queue->messages.push_back (std::move (next));
      }
      queue->signal ();
    };
}

std::function<void ()>
command_service::signal () const
{
  return [queue = data->inbox] { queue->signal (); };
}

void
command_service::core::run_until (const std::function<bool ()> &done)
{
  while (!done ())
    {
      const auto seen = inbox->sequence.load ();
      // a publisher can destroy a script host. its final reply can arrive
      // now, even though a command may run only after publication
      if (events.publishing ())
        inbox->dispatch ();
      else
        poll ();
      if (!done ())
        inbox->sequence.wait (seen);
    }
}

void
command_service::run_until (const std::function<bool ()> &done)
{
  const auto owner = data;
  owner->run_until (done);
}

void
command_service::cancel ()
{
  data->cancel (false);
}

void
command_service::stop ()
{
  data->cancel (true);
}

void
command_service::observe (core::listener receiver)
{
  data->observer
      = receiver
            ? std::make_shared<const core::listener> (std::move (receiver))
            : nullptr;
}

void
command_service::set_engine (std::shared_ptr<render_dispatch> engine)
{
  data->options.execution = std::move (engine);
}

bool
command_service::read_only () const
{
  return data->options.read_only;
}

void
command_service::add_destination (destination receiver)
{
  if (receiver.id.empty () || !receiver.store)
    throw std::invalid_argument ("incomplete destination");
  auto entry = std::make_shared<const registration> (std::move (receiver));
  if (!data->destinations.emplace (entry->receiver.id, entry).second)
    throw std::invalid_argument ("destination already registered");
}

std::weak_ptr<const registration>
command_service::add_storage (std::string id, open_storage open)
{
  if (id.empty () || !open)
    throw std::invalid_argument ("incomplete destination");
  auto entry = std::make_shared<const registration> (destination{ id },
                                                     std::move (open));
  if (!data->destinations.emplace (std::move (id), entry).second)
    throw std::invalid_argument ("destination already registered");
  return entry;
}

void
command_service::remove_storage (
    const std::weak_ptr<const registration> &selected)
{
  if (auto entry = selected.lock ();
      entry && !entry->revoked.stop_requested ())
    remove_destination (entry->receiver.id);
}

void
command_service::remove_destination (std::string_view id)
{
  if (const auto it = data->destinations.find (id);
      it != data->destinations.end ())
    {
      auto entry = std::move (it->second);
      data->destinations.erase (it);
      entry->revoked.request_stop ();
    }
}
}
