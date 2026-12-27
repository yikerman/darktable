/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/lens_correction.h"
namespace Exiv2
{
class ExifData;
}

namespace dt
{
void read_lens_correction (const Exiv2::ExifData &tags,
                           lens_correction &result);
}
