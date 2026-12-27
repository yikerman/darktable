/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement colorharmonizer_laws{
  .half_size
  = { .035f, "reducing a picture can move the average hue across a "
             "palette boundary before the nonlinear attraction and blur" },
  .negative = "the reference clips working RGB below zero before entering UCS"
};
}
