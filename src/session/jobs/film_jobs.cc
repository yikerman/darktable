/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/film_jobs.hpp"
#include "catalog/keywords.h"
#include "core/work_queue.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
namespace fs = std::filesystem;
using local_files = std::vector<fs::path>;

static void
_scan (local_files &candidates, const fs::path &root,
       const import_options &settings, std::stop_token stop)
{
  if (!fs::is_directory (root))
    {
      candidates.push_back (root);
      return;
    }
  const auto start = candidates.size ();
  for (fs::recursive_directory_iterator it (root), end; it != end; ++it)
    {
      check_canceled (stop);
      const auto &path = it->path ();
      if (!settings.recursive || path.filename ().native ().starts_with ('.'))
        it.disable_recursion_pending ();
      if (path.filename ().native ().starts_with ('.')
          || !fs::is_regular_file (it->symlink_status ()))
        continue;
      auto suffix = path.extension ().string ();
      std::ranges::transform (
          suffix, suffix.begin (), [] (char c)
            { return std::tolower (static_cast<unsigned char> (c)); });
      if (suffix == ".xmp" || suffix == ".dtdata")
        continue;
      if (settings.ignore_jpeg && (suffix == ".jpg" || suffix == ".jpeg"))
        continue;
      candidates.push_back (path);
    }
  std::sort (candidates.begin () + start, candidates.end ());
}

namespace
{
struct transfer
{
  fs::path path;
  bool existing;
};

struct copy_plan
{
  const import_options &settings;
  catalog_store *catalog;
  fs::path root = fs::weakly_canonical (fs::absolute (settings.copy_to));
  version_id next = catalog ? next_image_id (*catalog) : version_id{ 1 };
  std::set<fs::path> names{}, folders{};
  unsigned sequence = 0;

  fs::path
  directory (const output_variables &v)
  {
    const fs::path relative = expand_filename (settings.subdirectory, v);
    if (relative.is_absolute () || relative.native ().contains ('\0'))
      throw std::invalid_argument (_ ("expected a relative import folder"));
    auto folder = root;
    for (const auto &part : relative)
      {
        if (part.empty () || part == ".")
          continue;
        folder /= part;
        if (part == ".." || names.contains (folder))
          throw std::invalid_argument (_ ("invalid import folder"));
        if (folders.insert (folder).second)
          {
            const auto status = fs::symlink_status (folder);
            if (fs::exists (status) && !fs::is_directory (status))
              throw std::invalid_argument (
                  _ ("import folder is not a directory"));
          }
      }
    return folder;
  }

  fs::path
  filename (const output_variables &v) const
  {
    if (!settings.filename)
      return v.path.filename ();
    auto text = expand_filename (*settings.filename, v);
    text.erase (text.find_last_not_of (" \t\n\r\v\f") + 1);
    const fs::path name = text;
    if (name.empty () || name.has_parent_path () || name == "." || name == ".."
        || text.contains ('\0'))
      throw std::invalid_argument (_ ("invalid import filename"));
    return name;
  }

  transfer
  reserve (const photo_import &photo, std::stop_token stop)
  {
    output_variables v{ .path = photo.location,
                        .metadata = photo.metadata,
                        .jobcode = settings.jobcode,
                        .sequence = ++sequence,
                        .next_id = next,
                        .stars
                        = *photo.initial.rejected ? -1 : *photo.initial.rating,
                        .environment = settings.environment };
    ++next.value;
    for (const auto &[key, value] : photo.initial.metadata)
      v.metadata[key] = *value;
    const auto folder = directory (v);
    const auto first = filename (v);
    auto name = first;
    std::set<fs::path> tried{ first };
    for (;;)
      {
        check_canceled (stop);
        auto path = folder / name;
        if (!names.contains (path) && !folders.contains (path)
            && (!catalog
                || can_import_at (*catalog, path, photo.defaults->source)))
          {
            const auto status = fs::symlink_status (path);
            if (!fs::exists (status)
                || (fs::is_regular_file (status)
                    && std::holds_alternative<resolved_source> (
                        resolve_source (photo.defaults->source, path))))
              {
                names.emplace (path);
                return { std::move (path), fs::exists (status) };
              }
          }
        ++v.conflict;
        v.sequence = ++sequence;
        auto retry = filename (v);
        if (!tried.insert (retry).second)
          retry = std::format ("{}_{:02}{}", first.stem ().string (),
                               v.conflict, first.extension ().string ());
        name = std::move (retry);
      }
  }
};

void
_publish (photo_import &photo, const transfer &destination,
          std::stop_token stop)
{
  const auto &path = destination.path;
  if (fs::weakly_canonical (path.parent_path ()) != path.parent_path ())
    throw std::runtime_error (_ ("import folder changed"));
  if (destination.existing && !fs::is_regular_file (fs::symlink_status (path)))
    throw std::runtime_error (_ ("existing import file changed"));
  const auto bytes = resolve_source (
      photo.defaults->source, destination.existing ? path : photo.location);
  const auto *original = std::get_if<resolved_source> (&bytes);
  if (!original)
    throw std::runtime_error (
        _ ("original changed or unavailable during import"));
  if (!destination.existing)
    {
      fs::create_directories (path.parent_path ());
      copy_original (path, original->source, stop);
    }
  photo.location = path;
}
}

import_result
prepare_imports (
    const local_files &files, const import_options &settings,
    std::stop_token stop,
    const std::function<void (std::size_t, std::size_t)> &progress,
    catalog_store *catalog)
{
  if (settings.new_only && !catalog)
    throw std::invalid_argument (
        _ ("checking for new originals requires a catalog"));
  for (const auto &tag : settings.tags)
    if (!valid_tag_name (tag) || internal_tag (tag))
      throw std::invalid_argument (_ ("invalid import tag"));

  import_result result;
  local_files candidates;
  for (const auto &path : files)
    {
      check_canceled (stop);
      try
        {
          _scan (candidates, path, settings, stop);
        }
      catch (const fs::filesystem_error &error)
        {
          result.failures.push_back (error.what ());
        }
    }
  const bool copy = !settings.copy_to.empty ();
  const auto total = candidates.size () * (copy ? 2 : 1);
  std::set<source_id> seen;
  for (std::size_t i = 0; i < candidates.size (); ++i)
    {
      const auto &path = candidates[i];
      if (progress)
        progress (i, total);
      check_canceled (stop);
      try
        {
          const auto file = read_import_file (path, stop);
          const auto source = file.source.id ();
          if (!copy && catalog && !can_import_at (*catalog, file.path, source))
            throw std::invalid_argument (
                _ ("original path in use - copy to a new location"));
          if (settings.new_only
              && (!seen.insert (source).second
                  || !source_versions (*catalog, source).empty ()))
            continue;
          auto photo = prepare_import (file, stop, settings.rating);
          set_output (photo, settings.output);
          for (const auto &[key, value] : settings.metadata)
            photo.initial.metadata[key] = value;
          for (const auto &tag : settings.tags)
            photo.initial.tags.emplace (tag, true);
          result.photos.push_back (std::move (photo));
        }
      catch (const job_canceled &)
        {
          throw;
        }
      catch (const std::exception &error)
        {
          result.failures.push_back (path.string () + " - " + error.what ());
        }
    }
  if (!copy)
    return result;

  copy_plan plan{ settings, catalog };
  std::vector<transfer> transfers;
  for (const auto &photo : result.photos)
    transfers.push_back (plan.reserve (photo, stop));

  auto pending = std::exchange (result.photos, {});
  for (std::size_t i = 0; i < pending.size (); ++i)
    {
      if (progress)
        progress (total - pending.size () + i, total);
      check_canceled (stop);
      auto &photo = pending[i];
      try
        {
          _publish (photo, transfers[i], stop);
          result.photos.push_back (std::move (photo));
        }
      catch (const job_canceled &)
        {
          throw;
        }
      catch (const std::exception &error)
        {
          result.failures.push_back (photo.location.string () + " - "
                                     + error.what ());
        }
    }
  return result;
}
}
