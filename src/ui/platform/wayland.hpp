/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "color-management-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include <cstdint>
#include <gdk/gdk.h>
#include <gdk/wayland/gdkwayland.h>
#include <memory>

namespace dt::platform
{
template <auto destroy> struct release
{
  void
  operator() (auto *proxy) const
  {
    destroy (proxy);
  }
};
template <typename T, auto destroy>
using proxy = std::unique_ptr<T, release<destroy>>;

using description_proxy
    = proxy<wp_image_description_v1, wp_image_description_v1_destroy>;

struct compositor
{
  wl_compositor *surfaces = nullptr;
  wl_subcompositor *subsurfaces = nullptr;
  wl_shm *shm = nullptr;
  wp_viewporter *viewports = nullptr;
  wp_color_manager_v1 *colors = nullptr;
  std::uint32_t features = 0, transfers = 0, primaries = 0, intents = 0;
  bool half_float = false;

  bool
  complete () const
  {
    const auto has
        = [] (std::uint32_t set, int bit) { return bool (set >> bit & 1); };
    return surfaces && subsurfaces && shm && viewports && colors && half_float
           && has (features, WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC)
           && has (features, WP_COLOR_MANAGER_V1_FEATURE_SET_LUMINANCES)
           && has (transfers, WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR)
           && has (primaries, WP_COLOR_MANAGER_V1_PRIMARIES_SRGB)
           && has (primaries, WP_COLOR_MANAGER_V1_PRIMARIES_BT2020);
  }

  std::uint32_t
  intent () const
  {
    // frames reach down to no light at all. without black point compensation
    // a monitor clips every shadow below its own black. perceptual is the
    // one intent that is always there
    for (auto intent : { WP_COLOR_MANAGER_V1_RENDER_INTENT_RELATIVE_BPC,
                         WP_COLOR_MANAGER_V1_RENDER_INTENT_RELATIVE })
      if (intents >> intent & 1)
        return intent;
    return WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL;
  }
};

const compositor &wayland (GdkDisplay *display);
}
