/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement defringe_laws{
  .half_size = { .025f, "resampling changes the fringe decision and the "
                        "discrete set of neighbors before averaging" },
  .everything = "the Gaussian derivative scans to both ends of each axis, "
                "the global estimate covers the frame, and local mode "
                "carries estimates in raster order",
};
}
