/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement negadoctor_laws{
  .half_size = { .005f, "at D max 0.1 the twentieth power precedes paper "
                        "gamma (0.00474 at seed 1755)" },
  .bright = "transmission above the clear film base can only print black",
  .negative = "density uses a -32 EV transmission floor"
};
}
