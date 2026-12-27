/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
// the smooth test waves have at most 3 * .15 * 2 pi / 96 slope per axis.
// the rounded mip and rotating about the frame center change sampling phase
extern const statement overlay_laws{
  .half_size = { .03f, "a sample of phase at the edge of a rotated image" }
};
}
