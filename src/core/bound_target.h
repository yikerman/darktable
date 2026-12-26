/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"
#include "core/source.h"

namespace dt
{
enum class device_kind
{
  matrix_display,
  lut_display,
  printer
};

struct bound_target
{
  dt_color_target_t settings;
  std::optional<pinned_asset> profile;
  color_model model;
  bool linear_rgb = false;
  device_kind device = device_kind::matrix_display;

  bool operator== (const bound_target &other) const;
};

struct display_targets
{
  bound_target monitor;
  std::optional<bound_target> proof{};
  bool paper = false;
};

// whether an RGB profile is a matrix and nothing else
bool linear_profile (const pinned_asset &profile);

bool profile_has_intents (const pinned_asset &profile);

// the caller chooses profile bytes by content. a worker never opens a
// filename.
bound_target bind_target (dt_color_target_t settings,
                          std::optional<pinned_asset> profile = {});
// a display simulation uses the primaries independently of its transfer curve
bound_target bind_proof (dt_color_target_t device,
                         std::optional<pinned_asset> profile = {});
bound_target bind_delivery (dt_color_target_t image,
                            std::optional<pinned_asset> profile,
                            const std::optional<bound_target> &replacement);
}
