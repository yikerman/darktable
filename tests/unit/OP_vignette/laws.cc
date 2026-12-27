/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement vignette_laws{
  .half_size = { .012f, "narrow cosine feathers and sample-keyed dither do "
                        "not commute with reconstruction at half size" },
  .window = { 8e-6f, "the scalar and vector powers round differently and "
                     "the feather multiplies their difference" }
};
}
