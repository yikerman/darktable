/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/library.h"

namespace dt
{
struct import_rating
{
  int initial = 1;
  bool ignore_exif = false;
};

// keep the bytes for one candidate until deciding whether to decode it
struct import_file
{
  std::filesystem::path path;
  pinned_source source;
  std::string modified;
};

import_file read_import_file (const std::filesystem::path &file,
                              std::stop_token stop = {});
photo_import prepare_import (const import_file &file,
                             std::stop_token stop = {},
                             import_rating rating = {});

photo_import prepare_import (const std::filesystem::path &file,
                             std::stop_token stop = {},
                             import_rating rating = {});
// the color space for exports of a new photograph
void set_output (photo_import &photo,
                 dt_colorspaces_color_profile_type_t type);
}
