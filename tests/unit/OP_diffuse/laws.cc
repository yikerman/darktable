/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/op_laws.hpp"

namespace dt::laws
{
extern const statement diffuse_laws{
  .half_size = { 2.1f, "a coarser grid omits fine wavelet bands, and repeated "
                       "sharpening amplifies these sampling differences" },
  .channel_drift = bound{ 0x1p64f, "repeated sharpening can overflow squared "
                                   "detail and spread the resulting resets "
                                   "across all scales" },
  .negative
  = "the reference clips in the active region at every synthesis step"
};
}
