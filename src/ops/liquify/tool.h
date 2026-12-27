/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once
#include "settings.h"

#include <set>

namespace dt::ops
{
enum class warp_handle
{
  none,
  path,
  knot,
  first,
  second,
  radius,
  center,
  feather,
  strength
};
struct warp_hit
{
  warp_handle handle = warp_handle::none;
  std::size_t index = 0;
  float t = 0;
};
warp_hit warp_pick (const liquify_settings &p,
                    const std::set<std::size_t> &selected, warp_point q,
                    float reach);
void smooth_warps (liquify_settings &p);
void warp_drag (liquify_settings &p, warp_hit hit, warp_point q);
void warp_click (liquify_settings &p, warp_hit hit, bool alt);
void warp_delete (liquify_settings &p, warp_hit hit);
}
