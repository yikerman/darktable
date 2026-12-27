/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement profile_gamma_laws{
  .negative = "the logarithm floors the signal at one count of a 16-bit sensor"
};
}
