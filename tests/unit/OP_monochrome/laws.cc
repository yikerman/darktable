/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement monochrome_laws{
  .window = { 2e-5f, "a place in the bilateral grid is rounded" }
};
}
