/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement hazeremoval_laws{
  .half_size
  = { .18f, "resampling can change which pixels survive the two "
            "percentiles, changing the atmosphere of the whole image" },
  .everything
  = "the atmosphere depends on the whole dark channel at nonzero strength"
};
}
