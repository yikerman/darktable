/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"
#include "core/source.h"
#include <array>

namespace dt
{
// XYZ D50, with each input's three contributions adjacent as in
// kernels/color.h
struct working_matrices
{
  std::array<float, 9> to_xyz, from_xyz;
};

const working_matrices &
working_profile (dt_colorspaces_color_profile_type_t working);

// the linear space with the primaries of a gamut
const working_matrices &gamut_profile (color_gamut gamut);

// linear primaries of a built-in RGB encoding
const working_matrices &
output_primaries (dt_colorspaces_color_profile_type_t type);
// the columns from one linear space to another
std::array<float, 9> matrix_between (const working_matrices &from,
                                     const working_matrices &to);

std::array<float, 9>
input_to_working (dt_colorspaces_color_profile_type_t type,
                  dt_colorspaces_color_profile_type_t working);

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

enum class window_encoding
{
  monitor,
  srgb
};

struct display_targets
{
  bound_target monitor;
  std::optional<bound_target> proof{};
  bool paper = false;
  window_encoding tones = window_encoding::monitor;

  bound_target window_profile () const;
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
