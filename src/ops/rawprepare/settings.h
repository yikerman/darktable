/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
// the black and white levels are facts of the original
struct rawprepare_settings
{
  static constexpr auto name = "rawprepare";
  bool operator== (const rawprepare_settings &) const = default;
};
}

namespace dt
{
using ops::rawprepare_settings;
}
