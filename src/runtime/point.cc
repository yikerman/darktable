/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/point.h"

#include "codecs/icc.h"
#include "core/bound_target.h"
#include "runtime/matrix.h"

#include "kernels/clip_gamut.h"
#include "kernels/lab_to_rgb.h"
#include "kernels/primaries.h"
#include "kernels/rgb_to_lab.h"

#include <stdexcept>

namespace dt
{
std::optional<working_matrices>
delivery_primaries (const bound_target &target)
{
  if (target.model != color_model::rgb)
    return working_profile (DT_COLORSPACE_LIN_REC2020);
  if (!target.profile)
    return output_primaries (target.settings.type);
  if (profile_has_intents (*target.profile))
    return {};
  const auto profile = icc::open (*target.profile);
  cmsMAT3 matrix;
  int i = 0;
  for (auto tag :
       { cmsSigRedColorantTag, cmsSigGreenColorantTag, cmsSigBlueColorantTag })
    {
      const auto *v
          = static_cast<const cmsCIEXYZ *> (cmsReadTag (profile.get (), tag));
      if (!v)
        return {};
      matrix.v[0].n[i] = v->X;
      matrix.v[1].n[i] = v->Y;
      matrix.v[2].n[i] = v->Z;
      ++i;
    }
  cmsMAT3 reverse;
  if (!_cmsMAT3inverse (&matrix, &reverse))
    return {};
  return working_matrices{ columns (matrix), columns (reverse) };
}

static image_buffer
_point (device_chain &chain, const image_buffer &input, color_model from,
        color_model to, const auto &kernel, auto... args)
{
  if (input.format ().model != from)
    throw std::invalid_argument ("wrong point operation color model");
  return invoke_image (chain, input.bounds (), { to, input.format ().role },
                       input.grid (), kernel, input, args...);
}

image_buffer
apply_matrix (device_chain &chain, const image_buffer &rgb,
              const std::array<float, 9> &m)
{
  return _point (chain, rgb, color_model::rgb, color_model::rgb,
                 kernels::primaries, m[0], m[1], m[2], m[3], m[4], m[5], m[6],
                 m[7], m[8]);
}

image_buffer
change_space (device_chain &chain, const image_buffer &rgb,
              dt_colorspaces_color_profile_type_t from,
              dt_colorspaces_color_profile_type_t to)
{
  return from == to ? rgb
                    : apply_matrix (chain, rgb,
                                    matrix_between (working_profile (from),
                                                    working_profile (to)));
}

image_buffer
clip_gamut (device_chain &chain, const image_buffer &rgb, color_gamut gamut,
            dt_colorspaces_color_profile_type_t working)
{
  if (gamut == color_gamut::unlimited)
    return rgb;
  const auto &edge = gamut_profile (gamut), &space = working_profile (working);
  const auto to = matrix_between (space, edge),
             from = matrix_between (edge, space);
  return _point (chain, rgb, color_model::rgb, color_model::rgb,
                 kernels::clip_gamut, to[0], to[1], to[2], to[3], to[4], to[5],
                 to[6], to[7], to[8], from[0], from[1], from[2], from[3],
                 from[4], from[5], from[6], from[7], from[8]);
}

image_buffer
rgb_to_lab (device_chain &chain, const image_buffer &rgb,
            dt_colorspaces_color_profile_type_t working)
{
  const auto &m = working_profile (working).to_xyz;
  return _point (chain, rgb, color_model::rgb, color_model::lab,
                 kernels::rgb_to_lab, m[0], m[1], m[2], m[3], m[4], m[5], m[6],
                 m[7], m[8]);
}

image_buffer
lab_to_rgb (device_chain &chain, const image_buffer &lab,
            dt_colorspaces_color_profile_type_t working)
{
  const auto &m = working_profile (working).from_xyz;
  return _point (chain, lab, color_model::lab, color_model::rgb,
                 kernels::lab_to_rgb, m[0], m[1], m[2], m[3], m[4], m[5], m[6],
                 m[7], m[8]);
}
}
