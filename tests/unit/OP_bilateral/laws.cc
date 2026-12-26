/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement bilateral_laws{
  // .003 above that size
  .half_size = { .2f, "if the short side has less than 12 sigma, the filter "
                      "gets a smaller radius or another method" }
};
}
