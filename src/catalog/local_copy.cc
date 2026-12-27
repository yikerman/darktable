/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/local_copy.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/catalog_schema/sql.h"
#include "core/work_queue.h"

#include <glib.h>

namespace dt
{
namespace fs = std::filesystem;

static fs::path
_cache ()
{
  return fs::weakly_canonical (fs::path (g_get_user_cache_dir ()) / "darktable"
                               / "originals");
}

static fs::path
_original (source_id source, const std::vector<source_location> &locations)
{
  for (const auto &[path, offline] : locations)
    if (!offline && fs::is_regular_file (fs::symlink_status (path))
        && std::holds_alternative<resolved_source> (
            resolve_source (source, path)))
      return path;
  return {};
}

static void
_forget (catalog_store &store, edit_events &events, source_id source,
         const fs::path &path)
{
  catalog_write tx (store);
  if (catalog_detail::reserved (tx, path)
      || fs::exists (fs::symlink_status (path)))
    throw std::invalid_argument ("local copy changed");
  statement (tx,
             "DELETE FROM locations WHERE source=? AND path=? AND offline=1",
             source.bytes, path.native ())
      .run ();
  auto change = catalog_detail::affected (tx, source);
  tx.commit ();
  events.publish (std::move (change));
}

void
make_local_copy (catalog_store &store, edit_events &events, source_id source,
                 std::stop_token stop)
{
  const auto locations = source_locations (store, source);
  for (const auto &[path, offline] : locations)
    if (offline)
      {
        if (std::holds_alternative<resolved_source> (
                resolve_source (source, path)))
          return;
        _forget (store, events, source, path);
      }
  const auto path = _original (source, locations);
  if (path.empty ())
    throw std::invalid_argument ("original unavailable");
  const auto directory = _cache ();
  fs::create_directories (directory);
  g_autofree char *token = g_uuid_string_random ();
  const auto copy
      = directory / (std::string (token) + path.extension ().string ());
  const auto intent = plan_file_op (store, source, file_operation::copy, path,
                                    copy, file_purpose::local);
  if (execute_file_op (store, events, intent, stop) != file_state::complete)
    throw std::runtime_error ("cannot verify local copy");
}

bool
drop_local_copy (catalog_store &store, edit_events &events, source_id source,
                 std::stop_token stop)
{
  const auto locations = source_locations (store, source);
  for (const auto &[path, offline] : locations)
    if (offline)
      {
        check_canceled (stop);
        if (!fs::exists (fs::symlink_status (path)))
          {
            _forget (store, events, source, path);
            continue;
          }
        if (path.parent_path () != _cache ()
            || catalog_detail::location (path) != path)
          throw std::invalid_argument (
              "location is outside the local copy directory");
        const auto intent = plan_file_op (store, source, file_operation::erase,
                                          path, {}, file_purpose::local);
        const auto state = execute_file_op (store, events, intent, stop);
        if (state == file_state::unchanged)
          return false;
        if (state != file_state::complete)
          throw std::runtime_error ("cannot verify local copy removal");
      }
  return true;
}
}
