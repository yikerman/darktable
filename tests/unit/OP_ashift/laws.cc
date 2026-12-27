/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement ashift_laws{
  .half_size = { 1.f, "the black boundary can cross a half-size sample, and a "
                      "strongly foreshortened region can span many input "
                      "samples within one output pixel" }
};
}
