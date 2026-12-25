/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/library.h"

namespace dt
{
// perform file I/O and resolve creation defaults before taking the writer slot
photo_import prepare_import (const std::filesystem::path &file,
                             std::stop_token stop = {});
// the color space for exports of a new photograph
void set_output (photo_import &photo,
                 dt_colorspaces_color_profile_type_t type);
}
