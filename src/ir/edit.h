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
#include <initializer_list>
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
  refinement refine{};
  bool operator== (const mask_member &) const = default;
};

struct mask_group
{
  std::vector<mask_member> members;
  // the operator for new members, even when the group is empty
  dt_masks_combine_t combine = DT_MASKS_COMBINE_MAXIMUM;
  std::string note{}; // built-in group key, independent of its editable name
  mask_group (std::initializer_list<mask_member> init = {}) : members (init) {}
  bool operator== (const mask_group &) const = default;
};

// the producer's side output, distinct from both a pinned gray plane and
// the coverage of its own blend
struct operation_raster
{
  bool operator== (const operation_raster &) const = default;
};

struct mask
{
  // shared masks are evaluated on the producer's grid, before its blend
  instance_id producer;
  std::variant<float, threshold, asset_id, mask_group, ellipse, gradient,
               stroke, parametric, operation_raster>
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
    if (const auto *group = std::get_if<mask_group> (&value))
      return std::ranges::any_of (group->members,
                                  [side] (const mask_member &member)
                                    {
                                      return member.enabled
                                             && member.refine.feather > 0
                                             && member.refine.from == side;
                                    });
    if (const auto *t = std::get_if<threshold> (&value))
      return t->from == side;
    if (const auto *p = std::get_if<parametric> (&value))
      return p->bands[std::size_t (side)].enabled;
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

inline bool
supports_blend (dt_develop_blend_mode_t flags, bool sensor = false)
{
  const auto m = unsigned (flags) & ~unsigned (DEVELOP_BLEND_REVERSE);
  if (sensor)
    return m == DEVELOP_BLEND_NORMAL2 || m == DEVELOP_BLEND_DIFFERENCE2
           || m == DEVELOP_BLEND_BOUNDED
           || (m >= DEVELOP_BLEND_LIGHTEN && m <= DEVELOP_BLEND_SUBTRACT)
           || (m >= DEVELOP_BLEND_SCREEN && m <= DEVELOP_BLEND_PINLIGHT);
  return m == DEVELOP_BLEND_NORMAL2 || m == DEVELOP_BLEND_DIFFERENCE2
         || (m >= DEVELOP_BLEND_MULTIPLY && m <= DEVELOP_BLEND_DIFFERENCE)
         || m == DEVELOP_BLEND_LIGHTNESS || m == DEVELOP_BLEND_CHROMATICITY
         || (m >= DEVELOP_BLEND_RGB_R && m <= DEVELOP_BLEND_RGB_B)
         || (m >= DEVELOP_BLEND_SUBTRACT_INVERSE
             && m <= DEVELOP_BLEND_HARMONIC_MEAN);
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
  float blend_ev = 0;
  bool blend_enabled = true;
  bool mask_locked = false;
  bool name_edited = false;
  bool
  has_blend () const
  {
    return coverage || opacity != 1 || mode != DEVELOP_BLEND_NORMAL2;
  }
  bool operator== (const instance &) const = default;
};

// how the colors of the original enter working RGB at the boundary given
// by valid_edit::working_start()
struct input_color
{
  // DT_COLORSPACE_NONE takes what the file says, and the camera matrix of a
  // sensor. DT_COLORSPACE_DNG_LOOK is the profile that a DNG carries
  dt_colorspaces_color_profile_type_t profile = DT_COLORSPACE_NONE;
  // of DT_COLORSPACE_FILE. for a sensor it can be a DCP file as well
  std::optional<asset_id> icc{};
  // colors outside of it move to its edge. bright ones stay as they are,
  // because light has no upper limit
  color_gamut gamut = color_gamut::unlimited;
  bool operator== (const input_color &) const = default;
};

// what a delivery is made for
struct output_color
{
  dt_color_target_t target;
  std::optional<asset_id> profile{}; // of a target with a file
  bool operator== (const output_color &) const = default;
};

// some of the colors of a document. what is absent stays as it is
struct color_change
{
  std::optional<input_color> input{};
  std::optional<dt_colorspaces_color_profile_type_t> working{};
  std::optional<output_color> output{};
  bool operator== (const color_change &) const = default;
};

// the colors of the original, the working space and the output are properties
// of the document. no instance of the stack can move, mask or disable them
struct edit
{
  source_id source{};
  input_traits input{};
  input_color color{};
  dt_colorspaces_color_profile_type_t working = default_working;
  std::vector<instance> stack;
  std::map<mask_id, mask> masks;
  dt_color_target_t output{ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 1,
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

inline edit
with_colors (edit image, const color_change &change)
{
  if (change.input)
    image.color = *change.input;
  if (change.working)
    image.working = *change.working;
  if (change.output)
    {
      image.output = change.output->target;
      image.output_profile = change.output->profile;
    }
  return image;
}

// null if the edit has no such instance. it points into the edit
inline const instance *
find_instance (const edit &image, instance_id id)
{
  const auto found = std::ranges::find (image.stack, id, &instance::id);
  return found == image.stack.end () ? nullptr : &*found;
}
}
