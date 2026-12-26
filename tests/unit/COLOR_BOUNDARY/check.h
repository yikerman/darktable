/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <stdexcept>

namespace dt::cases
{
inline void
check (bool value, std::source_location at = std::source_location::current ())
{
  if (value)
    return;
  std::fprintf (stderr, "failed %s:%u\n", at.file_name (), at.line ());
  std::abort ();
}

// relative above one
inline void
close (double actual, double expected, double eps,
       std::source_location at = std::source_location::current ())
{
  if (std::abs (actual - expected) <= eps * std::max (1., std::abs (expected)))
    return;
  std::fprintf (stderr, "%.8g and not %.8g\n", actual, expected);
  check (false, at);
}

inline bool
refuses (auto run)
{
  try
    {
      run ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}
}
