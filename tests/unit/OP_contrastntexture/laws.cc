/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement contrastntexture_laws{
  .half_size = { .08f, "halving drops the finest detail octave before the "
                       "guided blur, and tone slopes reach 32" },
  .everything = "the Gaussian recurrences start at both edges and clamp to "
                "the global moment range"
};
}
