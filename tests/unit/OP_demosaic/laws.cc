/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/demosaic/settings.h"
#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement demosaic_laws{
  .window = { 3e-6f, "each pass of the sharpening adds its rounding" },
  .offers_view =
      [] (const typed_settings &settings, const typed_settings &view,
          input_kind kind)
    {
      return settings.as<ops::demosaic_settings> ().supports (
          view.as<ops::demosaic_view> ().mask, kind);
    }
};
}
