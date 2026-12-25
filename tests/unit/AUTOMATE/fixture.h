/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/input.h"
#include "session/automation/commands.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <cstdio>
#include <source_location>

namespace dt::cases
{
using automation::list;
using automation::outcome;
using automation::record;
using automation::reply;
using automation::value;

inline void
check (bool passed, const std::string &detail = {},
       std::source_location site = std::source_location::current ())
{
  if (passed)
    return;
  std::fprintf (stderr, "%s:%u failed %s\n", site.file_name (), site.line (),
                detail.c_str ());
  throw std::runtime_error ("failed check");
}

inline const value &
at (const value &v, std::string_view key)
{
  return v.as<record> ()->find (key)->second;
}
inline const value &
at (const value &v, std::size_t i)
{
  return v.as<list> ()->at (i);
}
inline std::int64_t
integer (const value &v)
{
  return *v.as<std::int64_t> ();
}
inline std::string
text (const value &v)
{
  return *v.as<std::string> ();
}

inline const reply &
done (const reply &r,
      std::source_location site = std::source_location::current ())
{
  check (r.status == outcome::completed, r.message, site);
  return r;
}

inline void
write_flat (const std::filesystem::path &path, float level, int extent = 4)
{
  const auto file = create_tiff (path);
  auto *t = file.get ();
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, extent);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, extent);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField (t, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 32);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  std::vector<float> row (extent * 3, level);
  for (int y = 0; y < extent; ++y)
    if (TIFFWriteScanline (t, row.data (), y) < 0)
      throw std::runtime_error ("cannot write a flat fixture");
}

inline void
headless ()
{
  unsetenv ("DISPLAY");
  unsetenv ("WAYLAND_DISPLAY");
  unsetenv ("DBUS_SESSION_BUS_ADDRESS");
}
}
