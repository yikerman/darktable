/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/operation.h"

namespace dt::ops
{
extern operation_kernel crop, margins, quarter_turn;
}

namespace dt
{
operation_kernel &
kernel_for (std::string_view name)
{
  return name == "crop"      ? ops::crop
         : name == "margins" ? ops::margins
                             : ops::quarter_turn;
}
}
