/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "session/storage/share.hpp"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include <cstdio>
#include <fstream>
#include <source_location>

namespace dt::cases
{
inline void
check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    {
      std::fprintf (stderr, "failed %s:%u\n", at.file_name (), at.line ());
      std::abort ();
    }
}

inline std::string
read_file (const std::filesystem::path &path)
{
  std::ifstream input (path);
  check (bool (input));
  return { std::istreambuf_iterator<char> (input), {} };
}

// also covers the journal next to the catalog
inline bool
leaked (const std::filesystem::path &folder, const std::string &secret)
{
  for (const auto &file :
       std::filesystem::recursive_directory_iterator (folder))
    if (file.is_regular_file ()
        && read_file (file.path ()).find (secret) != std::string::npos)
      return true;
  return false;
}

inline photo_batch
pictures (const profile &paths, const char *folder)
{
  const auto dir = paths.output / folder;
  std::filesystem::create_directory (dir);
  const auto original = dir / "original.tif";
  write_chart (original);
  const auto source = pinned_source::read (original).value ();
  edit image{};
  image.source = source.id ();
  image.stack = { { instance_id{ 1 }, exposure_settings{ 1 } } };
  const auto root = cases::valid (image);
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  photo_batch batch{};
  batch.delivery.depth = precision::u8;
  export_output first{ dir / "a #'&%{1}.png", export_format::png };
  first.metadata = { { "title", "first </script> & \"test\"" },
                     { "artist", "Ada" },
                     { "description", "bright <scene>" } };
  export_output second{ dir / "test_two.png", export_format::png };
  second.metadata = { { "title", "second" } };
  batch.items.emplace_back (version_id{ 21 }, root, resources, first);
  batch.items.emplace_back (version_id{ 17 }, root, resources, second);
  return batch;
}
}
