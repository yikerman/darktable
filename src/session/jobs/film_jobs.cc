/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/film_jobs.hpp"
#include "catalog/edit_presets.h"
#include "catalog/keywords.h"
#include "codecs/geotags.h"
#include "core/geo.h"
#include "core/work_queue.h"
#include "session/thumbnail.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <glib/gi18n.h>
#include <tuple>
#include <utility>

namespace dt
{
namespace fs = std::filesystem;
using local_files = std::vector<fs::path>;

bool
raw_extension (std::string_view suffix)
{
  constexpr std::array raw{ ".3fr", ".ari", ".arw", ".bay", ".cr2", ".cr3",
                            ".crw", ".dc2", ".dcr", ".dng", ".erf", ".fff",
                            ".ia",  ".iiq", ".k25", ".kc2", ".kdc", ".mdc",
                            ".mef", ".mos", ".mrw", ".nef", ".nrw", ".orf",
                            ".ori", ".pef", ".raf", ".raw", ".rw2", ".rwl",
                            ".sr2", ".srf", ".srw", ".sti", ".x3f" };
  return std::ranges::contains (raw, suffix);
}

static bool
_scan (local_files &candidates, const fs::path &root,
       const import_options &settings, std::stop_token stop,
       bool browsing = false)
{
  if (!fs::is_directory (root))
    {
      candidates.push_back (root);
      return false;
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
      if (browsing || settings.raw_only)
        {
          constexpr std::array other{
            ".avci", ".avif", ".bmp",  ".bmq",  ".cap",  ".cin",  ".cine",
            ".cs1",  ".dcm",  ".dpx",  ".exr",  ".fit",  ".fits", ".fts",
            ".gif",  ".gpr",  ".hdr",  ".heic", ".heif", ".hej2", ".hif",
            ".j2c",  ".j2k",  ".jfif", ".jng",  ".jp2",  ".jpc",  ".jpeg",
            ".jpf",  ".jpg",  ".jpx",  ".jxl",  ".miff", ".mng",  ".pam",
            ".pbm",  ".pfm",  ".pgm",  ".png",  ".pnm",  ".ppm",  ".pxn",
            ".qoi",  ".qtk",  ".rdc",  ".tif",  ".tiff", ".webp"
          };
          if (!raw_extension (suffix)
              && (settings.raw_only || !std::ranges::contains (other, suffix)))
            continue;
        }
      candidates.push_back (path);
    }
  std::sort (candidates.begin () + start, candidates.end ());
  return true;
}

import_listing
list_imports (catalog_store &catalog, const fs::path &folder,
              const import_options &settings, std::stop_token stop,
              std::span<const std::filesystem::path> preselected)
{
  import_listing listing;
  local_files candidates;
  if (preselected.empty ())
    _scan (candidates, folder, settings, stop, true);
  else
    candidates.assign_range (preselected);
  for (const auto &path : candidates)
    try
      {
        const auto file = read_import_file (path, stop);
        const auto source = file.source.id ();
        listing.files.emplace_back (
            file.path, source, file.modified,
            !source_versions (catalog, source).empty ());
      }
    catch (const std::invalid_argument &e)
      {
        listing.failures.push_back (path.string () + " - " + e.what ());
      }
    catch (const fs::filesystem_error &e)
      {
        listing.failures.emplace_back (e.what ());
      }
  return listing;
}

static output_variables
_variables (const photo_import &photo, const import_options &settings)
{
  output_variables v{ .path = photo.location,
                      .metadata = photo.metadata,
                      .jobcode = settings.jobcode,
                      .stars
                      = *photo.initial.rejected ? -1 : *photo.initial.rating,
                      .environment = settings.environment };
  for (const auto &[color, included] : photo.initial.labels)
    if (included)
      v.labels.insert (color);
  for (const auto &[key, value] : photo.initial.metadata)
    v.metadata[key] = *value;
  for (const auto &[tag, included] : photo.initial.tags)
    if (included)
      {
        v.hierarchical_tags.insert (tag);
        v.flat_tags.insert (tag.substr (tag.rfind ('|') + 1));
      }
  return v;
}

thumbnail_ticket
import_thumbnail (catalog_store &catalog, const import_candidate &candidate,
                  int extent, bound_target monitor,
                  interpolation_filters filters, std::stop_token stop,
                  const import_options &settings)
{
  const auto file = read_import_file (candidate.path, stop);
  if (file.source.id () != candidate.source)
    throw std::invalid_argument (_ ("file changed - reload the folder"));
  import_assets assets{ &catalog };
  auto photo = prepare_photo_import (file, settings, stop, &assets);
  auto recipe = std::get<initial_recipe> (std::move (photo.prepared));
  recipe.resources.originals.at (candidate.source) = file.source;
  thumbnail_request request{ {},
                             { {}, candidate.source, {} },
                             thumbnail_kind::edited,
                             extent,
                             std::move (monitor),
                             std::move (recipe.root),
                             std::move (recipe.resources),
                             false,
                             filters };
  if (uses_variables (**request.root))
    {
      auto values = _variables (photo, settings);
      values.metadata.erase ("gps");
      request.variables
          = std::make_shared<const output_variables> (std::move (values));
    }
  return std::make_shared<const thumbnail_request> (std::move (request));
}

photo_import
prepare_photo_import (const import_file &file, const import_options &settings,
                      std::stop_token stop, import_assets *assets)
{
  auto photo = inspect_import (file, stop, settings.rating);
  set_output (photo, settings.output);
  for (const auto &[key, value] : settings.metadata)
    photo.initial.metadata[key] = value;
  if (!settings.formulas.empty ())
    photo.calculated.emplace (settings.formulas, settings.environment.time,
                              settings.environment.username, file.modified);
  if (!settings.import_tags)
    photo.initial.tags.clear ();
  for (const auto &tag : settings.tags)
    photo.initial.tags.emplace (tag, true);
  import_assets local;
  (assets ? *assets : local)
      .prepare (photo.prepared, photo.defaults, photo.metadata);
  check_canceled (stop);
  return photo;
}

std::string
import_datetime (std::string value)
{
  if (value.size () == 10)
    value += " 00:00:00";
  if (value.size () < 19 || value[4] != ':' || value[7] != ':'
      || value[10] != ' ')
    throw std::invalid_argument (_ ("invalid override date/time format"));
  value[4] = value[7] = '-';
  value[10] = 'T';
  geo::parse_time (value, "UTC");
  return value;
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

  version_id next = catalog ? next_image_id (*catalog) : version_id{ 1 };
  std::set<fs::path> names{}, folders{};
  unsigned sequence = 0;

  std::pair<fs::path, fs::path>
  paths (const output_variables &v, bool pending_metadata = false) const
  {
    const fs::path relative = expand_filename (settings.subdirectory, v);
    // an unknown leading field in $(EXIF.MODEL)/... expands to empty
    const bool absolute = pending_metadata
                              ? fs::path (settings.subdirectory).is_absolute ()
                              : relative.is_absolute ();
    if (absolute || relative.native ().contains ('\0'))
      throw std::invalid_argument (_ ("expected a relative import folder"));
    fs::path base = settings.copy_to;
    if (settings.base_pattern)
      {
        base = expand_filename (*settings.base_pattern, v);
        if (!base.is_absolute () || base.native ().contains ('\0')
            || std::ranges::contains (base, fs::path ("..")))
          throw std::invalid_argument (
              _ ("expected an absolute base directory"));
      }
    if (std::ranges::contains (relative, fs::path ("..")))
      throw std::invalid_argument (_ ("invalid import folder"));
    return { std::move (base), relative };
  }

  fs::path
  directory (const output_variables &v)
  {
    auto [base, relative] = paths (v);
    auto folder = fs::weakly_canonical (fs::absolute (base));
    if (names.contains (folder)
        || (fs::exists (folder) && !fs::is_directory (folder)))
      throw std::invalid_argument (_ ("import folder is not a directory"));
    folders.insert (folder);
    for (const auto &part : relative)
      {
        if (part.empty () || part == ".")
          continue;
        folder /= part;
        if (names.contains (folder))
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
  filename (const output_variables &v, bool pending_metadata = false) const
  {
    if (!settings.filename)
      return v.path.filename ();
    auto text = expand_filename (*settings.filename, v);
    text.erase (text.find_last_not_of (" \t\n\r\v\f") + 1);
    const fs::path name = text;
    const auto empty
        = name.empty ()
          && !(pending_metadata && settings.filename->contains ("$("));
    if (empty || name.has_parent_path () || name == "." || name == ".."
        || text.contains ('\0'))
      throw std::invalid_argument (_ ("invalid import filename"));
    return name;
  }

  transfer
  reserve (const photo_import &photo, std::stop_token stop)
  {
    auto v = _variables (photo, settings);
    v.sequence = ++sequence;
    v.next_id = next;
    ++next.value;
    const auto folder = directory (v);
    const auto first
        = settings.original_name ? v.path.filename () : filename (v);
    return reserve (v, folder, first, photo.defaults->source, stop);
  }

  transfer
  reserve (output_variables &v, const fs::path &folder, const fs::path &first,
           source_id source, std::stop_token stop)
  {
    auto name = first;
    std::set<fs::path> tried{ first };
    for (;;)
      {
        check_canceled (stop);
        auto path = folder / name;
        if (!names.contains (path) && !folders.contains (path)
            && (!catalog || can_import_at (*catalog, path, source)))
          {
            const auto status = fs::symlink_status (path);
            if (!fs::exists (status)
                || (fs::is_regular_file (status)
                    && std::holds_alternative<resolved_source> (
                        resolve_source (source, path))))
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
_check_destination (const transfer &destination)
{
  const auto &path = destination.path;
  if (fs::weakly_canonical (path.parent_path ()) != path.parent_path ())
    throw std::runtime_error (_ ("import folder changed"));
  if (destination.existing && !fs::is_regular_file (fs::symlink_status (path)))
    throw std::runtime_error (_ ("existing import file changed"));
}

void
_publish (photo_import &photo, const transfer &destination,
          std::stop_token stop)
{
  _check_destination (destination);
  const auto &path = destination.path;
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

void
check_download_names (const import_options &settings, const fs::path &name)
{
  const copy_plan plan{ settings, nullptr };
  output_variables v{ .path = name,
                      .jobcode = settings.jobcode,
                      .environment = settings.environment };
  plan.paths (v, true);
  if (!settings.original_name)
    {
      v.sequence = 1;
      plan.filename (v, true);
    }
}

void
download_batch::select (const fs::path &remote)
{
  selected[remote.parent_path () / remote.stem ()].extensions.insert (
      remote.extension ());
}

fs::path
download_batch::save (catalog_store &store, const fs::path &remote,
                      const pinned_source &file)
{
  copy_plan plan{ .settings = settings,
                  .catalog = &store,
                  .sequence = sequence };
  output_variables v{ .path = remote.filename (),
                      .metadata = read_camera (file.bytes ()),
                      .jobcode = settings.jobcode,
                      .sequence = sequence,
                      .next_id = plan.next,
                      .environment = settings.environment };
  v.metadata.merge (geo::read_fields (file.bytes ()).metadata);

  auto &members = selected[remote.parent_path () / remote.stem ()];
  fs::path first;
  if (!members.destination.empty ())
    {
      first = members.destination;
      first.replace_extension (remote.extension ());
    }
  else
    {
      auto folder = plan.directory (v);
      // keeping the camera name does not consume a pattern expansion
      if (!settings.original_name)
        v.sequence = ++plan.sequence;
      first = folder / (settings.original_name ? v.path : plan.filename (v));
    }

  // reserving a raw before noticing an occupied JPEG would group the
  // unrelated originals at catalog/library.cc:18-49
  const auto occupied = [&] (const fs::path &path)
    {
      for (const auto &extension : members.extensions)
        {
          if (extension == remote.extension ())
            continue;
          auto sibling = path;
          sibling.replace_extension (extension);
          if (fs::exists (fs::symlink_status (sibling))
              || !location_versions (store, sibling).empty ()
              || !can_import_at (store, sibling, file.id ()))
            return true;
        }
      return false;
    };
  for (;;)
    {
      const auto target = plan.reserve (v, first.parent_path (),
                                        first.filename (), file.id (), {});
      if (members.destination.empty () && occupied (target.path))
        continue;
      _check_destination (target);
      if (!target.existing)
        {
          fs::create_directories (target.path.parent_path ());
          try
            {
              copy_original (target.path, file);
            }
          catch (const std::system_error &error)
            {
              if (error.code () == std::errc::file_exists)
                continue;
              throw;
            }
        }
      members.destination = target.path;
      sequence = plan.sequence;
      return target.path;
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
  struct directory_input
  {
    std::size_t start, end;
  };
  const bool copy = settings.base_pattern || !settings.copy_to.empty ();
  local_files candidates;
  std::vector<directory_input> directories;
  for (const auto &path : files)
    {
      check_canceled (stop);
      const auto start = candidates.size ();
      bool directory = false;
      try
        {
          directory = _scan (candidates, path, settings, stop);
        }
      catch (const fs::filesystem_error &error)
        {
          result.failures.push_back (error.what ());
          directory = true;
        }
      if (!copy && directory && start < candidates.size ())
        directories.emplace_back (start, candidates.size ());
    }
  const auto total = candidates.size () * (copy ? 2 : 1);
  std::set<source_id> seen;
  import_assets assets{ catalog };
  auto directory = directories.begin ();
  struct admitted_roll
  {
    glong length;
    fs::path filename, folder;
  };
  std::optional<admitted_roll> nearest;
  auto add_roll = [&] (fs::path roll)
    {
      if (result.input_rolls.empty () || result.input_rolls.back () != roll)
        result.input_rolls.push_back (std::move (roll));
    };
  auto finish_directory = [&]
    {
      if (nearest)
        {
          add_roll (std::move (nearest->folder));
          nearest.reset ();
        }
    };
  for (std::size_t i = 0; i < candidates.size (); ++i)
    {
      if (directory != directories.end () && directory->end == i)
        {
          finish_directory ();
          ++directory;
        }
      const auto &path = candidates[i];
      if (progress)
        progress (i, total);
      check_canceled (stop);
      try
        {
          const auto file = read_import_file (path, stop);
          const auto source = file.source.id ();
          if (!settings.selected.empty ()
              && settings.selected.at (file.path) != source)
            throw std::invalid_argument (
                _ ("file changed - reload the folder"));
          if (!copy && catalog && !can_import_at (*catalog, file.path, source))
            throw std::invalid_argument (
                _ ("original path in use - copy to a new location"));
          if (settings.new_only
              && (!seen.insert (source).second
                  || !source_versions (*catalog, source).empty ()))
            continue;
          result.photos.push_back (
              prepare_photo_import (file, settings, stop, &assets));
        }
      catch (const job_canceled &)
        {
          throw;
        }
      catch (const std::exception &error)
        {
          result.failures.push_back (path.string () + " - " + error.what ());
          continue;
        }
      if (!copy)
        {
          const auto &location = result.photos.back ().location;
          auto folder = location.parent_path ();
          if (directory != directories.end () && directory->start <= i)
            {
              // the supplied roll is shortest when it has admitted originals
              const auto length = g_utf8_strlen (folder.c_str (), -1);
              auto filename = location.filename ();
              if (!nearest
                  || std::tie (length, filename, folder) < std::tie (
                         nearest->length, nearest->filename, nearest->folder))
                nearest.emplace (length, std::move (filename),
                                 std::move (folder));
              result.imported_directory = true;
            }
          else
            add_roll (std::move (folder));
        }
    }
  finish_directory ();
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
