/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/library_jobs.hpp"
#include "catalog/edit_presets.h"
#include "catalog/local_copy.h"
#include "codecs/input.h"
#include "core/work_queue.h"
#include "runtime/photo.h"
#include "session/edit_action.h"
#include "session/prepare_import.h"

#include <algorithm>
#include <gio/gio.h>
#include <glib/gi18n.h>
#include <unistd.h>

namespace dt
{
namespace fs = std::filesystem;

namespace
{
bool
_descriptive (const std::string &key)
{
  return key == "artist" || key == "copyright" || key == "description"
         || (key != "version_name"
             && std::ranges::find (camera_fields (), key, &camera_field::key)
                    == camera_fields ().end ());
}

void
_copy_set (auto &patch, const auto &existing, const auto &source, bool replace)
{
  if (replace)
    for (const auto &value : existing)
      patch[value] = false;
  for (const auto &value : source)
    patch[value] = true;
}
}

facts_change
transfer_metadata (catalog_store &store, edit_events &events,
                   std::span<const version_id> ids,
                   std::optional<version_id> source, metadata_classes fields,
                   bool overwrite)
{
  catalog_write tx (store);
  auto from = source ? read_facts (store, *source) : version_facts{};
  if (source)
    from.metadata = effective_metadata (store, *source);
  facts_change change;
  const bool replace = overwrite || !source;
  for (auto id : ids)
    {
      if (id == source)
        continue;
      const auto before = read_facts (store, id);
      facts_patch patch;
      if (fields.ratings)
        {
          patch.rating = from.rating;
          patch.rejected = from.rejected;
        }
      if (fields.colors)
        _copy_set (patch.labels, before.labels, from.labels, replace);
      if (fields.tags)
        _copy_set (patch.tags, before.tags, from.tags, replace);
      if (fields.geotags)
        patch.metadata["gps"] = from.metadata["gps"];
      if (fields.metadata)
        {
          if (replace)
            for (const auto &[key, value] : effective_metadata (store, id))
              if (_descriptive (key))
                patch.metadata[key] = "";
          for (const auto &[key, value] : from.metadata)
            if (_descriptive (key))
              patch.metadata[key] = value;
        }
      catalog_detail::change_version (tx, id, patch, change);
    }
  catalog_detail::publish (tx, events, change);
  return change;
}

facts_change
mark_monochrome (catalog_store &store, edit_events &events,
                 std::span<const version_id> ids, bool monochrome)
{
  catalog_write tx (store);
  facts_change change;
  for (auto id : ids)
    {
      const auto image = read_item (store, id);
      if (const auto i = image.source_metadata.find ("monochrome");
          i != image.source_metadata.end () && i->second == "1")
        continue;
      facts_patch patch;
      patch.metadata["monochrome"]
          = monochrome ? std::optional<std::string> ("1") : std::nullopt;
      catalog_detail::change_version (tx, id, patch, change);
    }
  catalog_detail::publish (tx, events, change);
  return change;
}

style_change
rotate_photos (catalog_store &store, edit_events &events,
               std::span<const version_info> targets, ops::orientation turn,
               std::stop_token stop)
{
  struct update
  {
    version_info version;
    revision_closure revision;
  };
  std::vector<update> changed;
  const bool naming = preset_naming (store);
  std::map<source_id, source_geometry> frames;
  for (const auto &version : targets)
    {
      check_canceled (stop);
      if (!version.head)
        throw std::invalid_argument (_ ("no edit to rotate"));
      auto original = load_owned_revision (store, *version.head);
      const auto &stack = original.root->stack;
      const auto flip = std::ranges::find_if (
          stack, [] (const instance &i)
            { return i.params.is<ops::flip_settings> (); });
      const bool insert = flip == stack.end ();
      if (turn == ops::orientation::automatic && (insert || !flip->enabled))
        continue;
      auto [entry, fresh] = frames.try_emplace (version.source);
      if (fresh)
        {
          auto bytes = resolve_source (store, version.source);
          auto *photo = std::get_if<resolved_source> (&bytes);
          if (!photo)
            throw std::invalid_argument (_ ("original unavailable"));
          entry->second
              = geometry_of (original_frame (decode_source (photo->source)));
        }
      instance_id target{};
      if (insert)
        {
          for (const auto &i : stack)
            target = std::max (i.id, target);
          if (target.value == std::numeric_limits<std::int64_t>::max ())
            throw std::overflow_error (_ ("no available instance id"));
          ++target.value;
        }
      else
        target = flip->id;
      edit_session session (original.root);
      session.bind_frame (entry->second);
      session.rejected_frame = [] (const char *reason)
        { throw std::invalid_argument (_ (reason)); };
      edit_events local;
      edit_actions actions (session, local);
      actions.automatic_names = naming;
      const auto result = actions.send (
          session.id (),
          orient_photo{ target, turn, entry->second.orientation, insert });
      if (result == action_result::rejected)
        throw std::invalid_argument (_ ("cannot rotate image"));
      if (result == action_result::changed)
        {
          original.root = session.accepted ();
          changed.push_back ({ version, std::move (original) });
        }
    }
  style_change change;
  catalog_change notice;
  catalog_write tx (store);
  for (const auto &[version, revision] : changed)
    {
      check_canceled (stop);
      const auto next
          = save_revision (tx, version, revision.root, revision.resources);
      if (!next)
        throw std::invalid_argument (
            _ ("an edit changed before the rotation was applied"));
      change.updates.push_back ({ version, *next });
      notice.versions.push_back (version.id);
    }
  tx.commit ();
  if (!notice.versions.empty ())
    events.publish (std::move (notice));
  return change;
}

library_selection
freeze_files (catalog_store &store, std::span<const version_id> ids)
{
  library_selection selections;
  std::map<fs::path, std::size_t> positions;
  for (auto id : ids)
    {
      const auto path = version_location (store, id);
      if (!path)
        throw std::invalid_argument (_ ("the original has no location"));
      auto [where, added] = positions.try_emplace (*path, selections.size ());
      if (added)
        selections.push_back (
            { find_version (store, id).value ().source, *path, {}, false });
      selections[where->second].versions.push_back (id);
    }
  for (auto &file : selections)
    file.shared
        = location_versions (store, file.path).size () > file.versions.size ();
  return selections;
}

void
trash_file (const fs::path &path)
{
  g_autoptr (GFile) file = g_file_new_for_path (path.c_str ());
  g_autoptr (GError) error = nullptr;
  if (!g_file_trash (file, nullptr, &error))
    throw std::runtime_error (error->message);
}

void
remove_empty_folders (const std::set<fs::path> &folders)
{
  for (const auto &folder : folders)
    if (rmdir (folder.c_str ()) && errno != ENOENT && errno != ENOTEMPTY)
      throw std::system_error (errno, std::generic_category (),
                               folder.string ());
}

library_result
operate_files (catalog_store &store, edit_events &events,
               library_action action, const library_selection &files,
               const fs::path &destination, std::stop_token stop,
               const std::function<void (std::size_t, std::size_t)> &progress,
               const trash_handler &send_to_trash, const retained_work *undo)
{
  using enum library_action;
  if (action == rename
      && (files.size () != 1 || !destination.has_filename ()
          || destination.parent_path () != files.front ().path.parent_path ()))
    throw std::invalid_argument (
        _ ("choose a new name in the original folder"));
  library_result result;
  std::set<source_id> seen;
  const bool deleting = action == erase || action == library_action::trash;
  for (std::size_t i = 0; i < files.size () && !stop.stop_requested (); ++i)
    {
      const auto &file = files[i];
      std::vector<version_id> retiring;
      try
        {
          if (action == cache || action == uncache || action == refresh)
            {
              if (action != refresh && !seen.insert (file.source).second)
                continue;
              if (action == cache)
                make_local_copy (store, events, file.source, stop);
              else if (action == uncache)
                {
                  if (!drop_local_copy (store, events, file.source, stop))
                    throw std::invalid_argument (_ (
                        "the original is offline - the local copy was kept"));
                }
              else
                {
                  auto photo = inspect_import (
                      read_import_file (file.path, stop), stop);
                  if (photo.defaults->source != file.source)
                    {
                      result.replaced.push_back (file.path);
                      throw std::invalid_argument (_ (
                          "the file changed - import it as a new original"));
                    }
                  if (seen.insert (file.source).second)
                    result.refreshed.push_back (std::move (photo));
                }
            }
          else if (deleting && file.shared)
            result.removed.append_range (file.versions);
          else
            {
              const auto target = deleting ? fs::path{}
                                  : action == rename
                                      ? destination
                                      : destination / file.path.filename ();
              const auto op = deleting         ? file_operation::erase
                              : action == copy ? file_operation::copy
                                               : file_operation::move;
              const auto purpose
                  = action == library_action::trash && !file.permanent
                        ? file_purpose::trash
                        : file_purpose::file;
              if (action == copy
                  && copy_existing (store, events, file.source, file.path,
                                    target, file.versions))
                continue;
              if (deleting
                  && last_location (store, file.source, file.path,
                                    file.versions, undo)
                  && !drop_local_copy (store, events, file.source, stop))
                throw std::invalid_argument (
                    _ ("the original is offline - the local copy was kept"));
              const auto intent
                  = plan_file_op (store, file.source, op, file.path, target,
                                  purpose, file.versions, undo);
              if (deleting)
                retiring = location_versions (store, file.path, true);
              if (execute_file_op (store, events, intent, stop, send_to_trash)
                  != file_state::complete)
                throw std::runtime_error (
                    _ ("file operation needs attention"));
              if ((deleting || action == move)
                  && fs::is_empty (file.path.parent_path ())
                  && read_roll (store, file.path.parent_path ())
                         .versions.empty ())
                result.empty_folders.insert (file.path.parent_path ());
            }
        }
      catch (const job_canceled &)
        {
          break;
        }
      catch (const std::exception &error)
        {
          result.failures.push_back (file.path.string () + " - "
                                     + error.what ());
          // cleanup may fail after retirement has committed. never offer
          // another deletion of a path that may already have a new owner
          if (deleting
              && (retiring.empty ()
                  || !location_versions (store, file.path, true).empty ()))
            {
              result.remaining.assign (files.begin () + i, files.end ());
              break;
            }
        }
      result.retired.append_range (retiring);
      if (progress)
        progress (i + 1, files.size ());
    }
  return result;
}
}
