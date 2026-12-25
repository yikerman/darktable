/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/point.h"

#include "kernels/lab_to_rgb.h"
#include "kernels/primaries.h"
#include "kernels/rgb_to_lab.h"

#include <stdexcept>

namespace dt
{
const working_matrices &
working_profile (dt_colorspaces_color_profile_type_t working)
{
  // LittleCMS D50 colorants and their inverse, before ICC tag quantization.
  // use the same D65 and primaries as common/colorspaces.h:47 and
  // common/colorspaces.c:62-73
  static constexpr working_matrices rec709{
    { .4360368528f, .2224817884f, .0139223444f, .3851236708f, .7169127513f,
      .0970781896f, .1430394764f, .0606054604f, .7138994659f },
    { 3.1342349459f, -.9787409952f, .0719688246f, -1.6172575870f,
      1.9161191219f, -.2290201438f, -.4906918995f, .0334379266f,
      1.4057798558f }
  };
  static constexpr working_matrices rec2020{
    { .6734748178f, .2790405552f, -.0019327097f, .1656754613f, .6753473430f,
      .0299814409f, .1250497209f, .0456121018f, .7968512688f },
    { 1.6472501748f, -.6826166041f, .0296786699f, -.3936258491f, 1.6476094545f,
      -.0629458369f, -.2359713534f, .0128130382f, 1.2538849114f }
  };
  switch (working)
    {
    case DT_COLORSPACE_LIN_REC709:
      return rec709;
    case DT_COLORSPACE_LIN_REC2020:
      return rec2020;
    default:
      throw std::invalid_argument ("unsupported linear working profile");
    }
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
