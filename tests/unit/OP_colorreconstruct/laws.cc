/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement colorreconstruct_laws{
  .half_size = { .02f, "clipping and nearest-node assignment happen before "
                       "averaging, so downsampling changes the donors" }
};
}
