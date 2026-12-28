/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/input.h"
#include "core/contract.hpp"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"

#include <exiv2/exiv2.hpp>

namespace dt::cases
{
inline void
write_frame (const std::filesystem::path &path,
             std::initializer_list<std::pair<const char *, const char *>> tags)
{
  auto file = Exiv2::ImageFactory::open (path.string ());
  file->readMetadata ();
  for (const auto &[key, value] : tags)
    check (!file->exifData ()[key].setValue (value));
  file->writeMetadata ();
}

inline decoded_image
framed_sensor (
    const std::filesystem::path &path,
    std::initializer_list<std::pair<const char *, const char *>> tags,
    int orientation = 1)
{
  write_sensor (path,
                { .kind = input_kind::bayer, .orientation = orientation });
  write_frame (path, tags);
  return decode_source (present (pinned_source::read (path)));
}
}
