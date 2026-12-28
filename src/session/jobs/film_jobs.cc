/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/film_jobs.hpp"
#include "core/work_queue.h"
#include "session/prepare_import.h"

#include <algorithm>
#include <cctype>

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

import_result
prepare_imports (
    const local_files &files, const import_options &settings,
    std::stop_token stop,
    const std::function<void (std::size_t, std::size_t)> &progress)
{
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
  for (std::size_t i = 0; i < candidates.size (); ++i)
    {
      const auto &path = candidates[i];
      if (progress)
        progress (i, candidates.size ());
      check_canceled (stop);
      try
        {
          auto photo = prepare_import (path, stop, settings.rating);
          set_output (photo, settings.output);
          photo.initial.metadata.insert (settings.metadata.begin (),
                                         settings.metadata.end ());
          if (!settings.copy_to.empty ())
            {
              const auto bytes = pinned_source::read (photo.location);
              if (!bytes || bytes->id () != photo.defaults->source)
                throw std::runtime_error ("original changed during import");
              photo.location = settings.copy_to / photo.location.filename ();
              copy_original (photo.location, *bytes, stop);
            }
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
  return result;
}
}
