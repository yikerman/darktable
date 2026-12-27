/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement cacorrectrgb_laws{
  .half_size = { .35f, "decimation changes which side of the local mean "
                       "samples occupy before iterative reweighting" },
  .negative = "the reference clips RGB below zero when applying correction",
  .everything = "the recursive Gaussian starts at both frame edges",
};
}
