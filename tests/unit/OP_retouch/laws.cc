/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement retouch_laws{
  .half_size = { .1f, "half the size has no samples for the finest layer" },
  .window = { 1e-4f, "a turned source is a position relative to the window" },
};
}
