/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement tonecurve_laws{
  .half_size = { .002f, "a steep lightness curve amplifies the 16-bit step "
                        "before the inverse Lab transform" },
  .window = { 5e-6f, "the scalar and vector powers round differently and "
                     "chroma subtracts two amplified cube roots" }
};
}
