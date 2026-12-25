/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/map_regions.h"

namespace dt::geo
{
struct place
{
  std::string name;
  point center;
  std::vector<point> outline;
};

std::vector<place> parse_places (std::string_view xml);
}
