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

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace dt
{
// the name of the saved values where they are the settings of an instance
using settings = operation_values;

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

// operations with their masks, without an original. a style carries them from
// one photograph to another
struct edit_fragment
{
  std::vector<instance> stack;
  std::map<mask_id, mask> masks;
  bool operator== (const edit_fragment &) const = default;
};

// null if the edit has no such instance. it points into the edit
inline const instance *
find_instance (const edit &image, instance_id id)
{
  const auto found = std::ranges::find (image.stack, id, &instance::id);
  return found == image.stack.end () ? nullptr : &*found;
}
}
