/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt
{
// edits constrain the sampling pattern independently of file and decoder
enum class input_kind
{
  rgb,
  bayer,
  xtrans,
  four_color,
  monochrome
};
}
