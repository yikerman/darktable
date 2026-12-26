/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement splittoning_laws{
  .bright = "a toned color is clamped to one, as in darktable",
  .negative = "a toned color is clamped to zero, as in darktable"
};
}
