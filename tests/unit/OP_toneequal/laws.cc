/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement toneequal_laws{
  // seed 530 gives 1.03335 with the reference guided filter and 1.03328 here
  .half_size
  = { 1.04f, "after contrast clips the low end, repeated local fits at "
             "different grid spacings can select opposite gains" }
};
}
