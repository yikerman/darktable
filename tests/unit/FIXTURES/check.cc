/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/cases.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <limits>

using namespace dt::cases;

int
main ()
{
  const profile paths;
  if (paths.home != std::getenv ("HOME")
      || paths.config != std::getenv ("XDG_CONFIG_HOME")
      || paths.cache != std::getenv ("XDG_CACHE_HOME"))
    return 1;
  if (!std::filesystem::is_empty (paths.config)
      || !std::filesystem::is_empty (paths.cache)
      || !std::filesystem::is_empty (paths.output)
      || std::filesystem::exists (paths.database))
    return 2;
  if (!std::ofstream (paths.database)
      || !std::ofstream (paths.output / "result"))
    return 3;

  for (int lane = 0; lane < 4; ++lane)
    {
      rgba sample = crossing.second;
      sample[lane] += 0.001f;
      if (matches (sample, crossing.second))
        return 4;
      sample[lane] = std::numeric_limits<float>::quiet_NaN ();
      if (matches (sample, crossing.second))
        return 5;
    }
  if (matches (crossing.first, crossing.second)
      || !matches (chart[below.index], below.second))
    return 6;
  if (bayer[sensor.active.y * sensor.full.width + sensor.active.x] != 300)
    return 7;
  auto rotated = sensor;
  rotated.exif_orientation = 1;
  if (rotated == sensor)
    return 8;
}
