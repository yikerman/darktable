/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement channelmixerrgb_laws{
  .half_size
  = { 1.f,
      "a signed channel mix can cross Y=0 between adjacent samples, clipping "
      "one monochrome result to zero while the average stays above white" },
  .negative = "the default clips negative RGB before adaptation"
};
}
