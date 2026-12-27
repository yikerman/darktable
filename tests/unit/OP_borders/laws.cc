/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement borders_laws{
  .half_size
  = { 1.f, "a crisp line rounds against the sampled margin and can appear or "
           "vanish over its entire perimeter at half size" }
};
}
