/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement bilat_laws{
  .half_size = { .008f, "sample spacing changes the pyramid's finest bands "
                        "and the bilateral grid" },
};
}
