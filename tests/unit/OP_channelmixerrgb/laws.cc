/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement channelmixerrgb_laws{
  .window = { 3e-6f, "large factors cancel for a light of one color" }
};
}
