/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <string_view>

namespace dt
{
inline constexpr std::string_view variable_name_chars
    = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._";

struct variable_field
{
  const char *name;
  std::string_view alias;
  const char *key;

  constexpr bool
  xmp () const
  {
    return std::string_view (name).starts_with ("Xmp.");
  }
};

inline constexpr std::array variable_fields{
  variable_field{ "EXIF.MAKER", "MAKER", "make" },
  variable_field{ "EXIF.MODEL", "MODEL", "model" },
  variable_field{ "EXIF.LENS", "LENS", "lens" },
  variable_field{ "EXIF.METERING", "", "metering_mode" },
  variable_field{ "EXIF.WHITEBALANCE", "", "white_balance" },
  variable_field{ "EXIF.EXPOSURE.PROGRAM", "", "exposure_program" },
  variable_field{ "VERSION.NAME", "VERSION_NAME", "version_name" },
  variable_field{ "Xmp.dc.title", "TITLE", "title" },
  variable_field{ "Xmp.dc.description", "DESCRIPTION", "description" },
  variable_field{ "Xmp.dc.creator", "CREATOR", "creator" },
  variable_field{ "Xmp.dc.publisher", "PUBLISHER", "publisher" },
  variable_field{ "Xmp.dc.rights", "RIGHTS", "rights" },
  variable_field{ "Xmp.acdsee.notes", "", "notes" },
  variable_field{ "Xmp.darktable.version_name", "", "version_name" },
  variable_field{ "Xmp.xmpMM.PreservedFileName", "", "preserved_filename" },
};
}
