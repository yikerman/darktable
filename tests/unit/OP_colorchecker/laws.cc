/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement colorchecker_laws{
  .window
  = { 3e-4f, "patches that nearly agree make large terms that cancel" },
  .device
  = { 2e-2f, "patches that nearly agree make large terms that cancel" }
};
}
