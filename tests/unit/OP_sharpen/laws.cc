/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement sharpen_laws{
  .half_size = { .16f, "the cap on Gaussian support and the unchanged border "
                       "are in samples" }
};
}
