/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement censorize_laws{
  .half_size
  = { 1.f,
      "resampling mixes random draws and moves quantized block boundaries" }
};
}
