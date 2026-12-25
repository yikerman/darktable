/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"
#include "core/identity.h"
#include "core/input_kind.h"
#include "ir/blend_mode.h"
#include "ir/edit_binding.h"
#include "ir/masks/combine.h"
#include "ir/masks/shape.h"
#include "ops/demosaic/settings.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace dt
{
struct exposure
{
  float ev = 0, black = 0;
  bool deflicker = false;
  float percentile = 50, target = -4;
  bool compensate_bias = false, compensate_highlights = true;
  bool operator== (const exposure &) const = default;
};

struct color_contrast
{
  float a_scale = 1, a_offset = 0, b_scale = 1, b_offset = 0;
  bool unbound = true;
  bool operator== (const color_contrast &) const = default;
};

struct raw_prepare
{
  bool operator== (const raw_prepare &) const = default;
};

struct white_balance
{
  std::array<float, 4> gains{ 1, 1, 1, 1 };
  bool operator== (const white_balance &) const = default;
};

struct calibration
{
  // absent means follow the effective white balance at this stage
  std::optional<std::array<float, 3>> illuminant;
  bool operator== (const calibration &) const = default;
};

struct overlay
{
  // no revision denotes this edit. no stage denotes the final working image.
  std::optional<revision_id> revision;
  std::optional<instance_id> through;
  bool operator== (const overlay &) const = default;
};

struct sigmoid_settings
{
  float contrast = 1.5f, skew = 0, white = 1, black = .000152f;
  bool operator== (const sigmoid_settings &) const = default;
};

struct blur
{
  std::int32_t radius = 1;
  bool operator== (const blur &) const = default;
};

struct seeded_noise
{
  std::uint32_t seed;
  float amplitude;
  bool operator== (const seeded_noise &) const = default;
};

struct clone_patch
{
  std::int32_t x, y, width, height, source_x, source_y;
  bool operator== (const clone_patch &) const = default;
};

using settings
    = std::variant<exposure, color_contrast, raw_prepare, white_balance,
                   demosaic, calibration, overlay, blur, seeded_noise,
                   clone_patch, sigmoid_settings, operation_values>;

// null for an operation that keeps the frame of its input
inline const operation_geometry *
geometry_of (const settings &params)
{
  const auto *op = std::get_if<operation_values> (&params);
  if (!op)
    return nullptr;
  const auto &geometry = operation (op->name).geometry;
  return geometry ? &*geometry : nullptr;
}

enum class channel
{
  red,
  green,
  blue
};

struct threshold
{
  guide from;
  channel component;
  float minimum;
  bool operator== (const threshold &) const = default;
};

struct mask_member
{
  mask_id child;
  dt_masks_combine_t combine;
  bool enabled = true;
  float opacity = 1;
  bool invert = false;
  bool operator== (const mask_member &) const = default;
};

using mask_group = std::vector<mask_member>;

struct mask
{
  // shared masks are evaluated on the producer's grid, before its blend
  instance_id producer;
  std::variant<float, threshold, asset_id, mask_group, ellipse, gradient,
               stroke, parametric>
      value;
  float opacity = 1;
  bool invert = false;
  bool enabled = true;
  refinement refine{};
  std::string name{};
  bool
  reads (guide side) const
  {
    if (!enabled)
      return false;
    if (refine.feather > 0 && refine.from == side)
      return true;
    if (const auto *t = std::get_if<threshold> (&value))
      return t->from == side;
    if (const auto *p = std::get_if<parametric> (&value))
      return p->from == side;
    return false;
  }
  bool operator== (const mask &) const = default;
};

inline std::optional<drawn_shape>
drawing (const mask &m)
{
  if (auto *e = std::get_if<ellipse> (&m.value))
    return *e;
  if (auto *g = std::get_if<gradient> (&m.value))
    return *g;
  if (auto *s = std::get_if<stroke> (&m.value))
    return *s;
  return {};
}

enum class blend_space
{
  scene,
  display,
  lab
};

inline bool
supports_blend (blend_space space, dt_develop_blend_mode_t flags)
{
  const auto m = unsigned (flags) & ~unsigned (DEVELOP_BLEND_REVERSE);
  if (m == DEVELOP_BLEND_NORMAL2 || m == DEVELOP_BLEND_DIFFERENCE2
      || (m >= DEVELOP_BLEND_MULTIPLY && m <= DEVELOP_BLEND_DIFFERENCE)
      || m == DEVELOP_BLEND_LIGHTNESS || m == DEVELOP_BLEND_CHROMATICITY)
    return true;
  if (space != blend_space::lab && m >= DEVELOP_BLEND_RGB_R
      && m <= DEVELOP_BLEND_RGB_B)
    return true;
  if (space == blend_space::scene)
    return m >= DEVELOP_BLEND_SUBTRACT_INVERSE
           && m <= DEVELOP_BLEND_HARMONIC_MEAN;
  if ((m >= DEVELOP_BLEND_LIGHTEN && m <= DEVELOP_BLEND_COLOR)
      || m == DEVELOP_BLEND_COLORADJUST || m == DEVELOP_BLEND_BOUNDED)
    return true;
  if (space == blend_space::display)
    return m == DEVELOP_BLEND_HSV_VALUE || m == DEVELOP_BLEND_HSV_COLOR;
  return m == DEVELOP_BLEND_LAB_LIGHTNESS || m == DEVELOP_BLEND_LAB_COLOR
         || (m >= DEVELOP_BLEND_LAB_L && m <= DEVELOP_BLEND_LAB_B);
}

struct instance
{
  instance_id id;
  settings params;
  bool enabled = true;
  std::optional<mask_id> coverage{};
  float opacity = 1;
  dt_develop_blend_mode_t mode = DEVELOP_BLEND_NORMAL2;
  std::string name{};
  blend_space space = blend_space::scene;
  float blend_ev = 0;
  bool operator== (const instance &) const = default;
};

struct edit
{
  source_id source{};
  input_kind input = input_kind::rgb;
  dt_colorspaces_color_profile_type_t working = DT_COLORSPACE_LIN_REC709;
  std::vector<instance> stack;
  std::map<mask_id, mask> masks;
  dt_color_target_t output{ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0,
                            DT_HDR_REFERENCE_WHITE_NITS };
  std::optional<asset_id> output_profile;
  bool operator== (const edit &) const = default;
};

// null if the edit has no such instance. it points into the edit
inline const instance *
find_instance (const edit &image, instance_id id)
{
  const auto found = std::ranges::find (image.stack, id, &instance::id);
  return found == image.stack.end () ? nullptr : &*found;
}
}
