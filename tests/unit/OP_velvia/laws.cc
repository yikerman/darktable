/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement velvia_laws{
  .bright = "the result is clamped to one, as in darktable",
  .negative = "the result is clamped to zero, as in darktable"
};
}
