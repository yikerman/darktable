/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement graduatednd_laws{
  .half_size = { .004f, "reduction crosses the clipped density ramp" }
};
}
