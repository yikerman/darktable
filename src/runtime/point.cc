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
  static constexpr working_matrices prophoto{
    { .7977007489f, .2880533175f, -.0000042096f, .1352014881f, .7118736043f,
      .0000151362f, .0312977630f, .0000730782f, .8248890734f },
    { 1.3459075878f, -.5446095271f, .0000168617f, -.2556183219f, 1.5081774366f,
      -.0000289786f, -.0510434893f, .0205298453f, 1.2122835744f }
  };
  switch (working)
    {
    case DT_COLORSPACE_PROPHOTO_RGB:
      return prophoto;
    case DT_COLORSPACE_LIN_REC709:
      return rec709;
    case DT_COLORSPACE_LIN_REC2020:
      return rec2020;
    default:
      throw std::invalid_argument ("unsupported linear working profile");
    }
}

const working_matrices &
gamut_profile (color_gamut gamut)
{
  // as above, with the primaries of common/colorspaces.c:78-82
  static constexpr working_matrices adobe{
    { .6097398959f, .3111113696f, .0194685582f, .2052789338f, .6256809500f,
      .0608792348f, .1491811704f, .0632076804f, .7445522070f },
    { 1.9625280562f, -.9787409952f, .0287117692f, -.6106672512f, 1.9161191219f,
      -.1407061237f, -.3413775011f, .0334379266f, 1.3492814109f }
  };
  switch (gamut)
    {
    case color_gamut::srgb:
    case color_gamut::rec709:
      return working_profile (DT_COLORSPACE_LIN_REC709);
    case color_gamut::adobe_rgb:
      return adobe;
    case color_gamut::rec2020:
      return working_profile (DT_COLORSPACE_LIN_REC2020);
    default:
      throw std::invalid_argument ("no primaries");
    }
}

const working_matrices &
output_primaries (dt_colorspaces_color_profile_type_t type)
{
  // LittleCMS D50 colorants and inverse from common/colorspaces.c:84-88,
  // before ICC quantization
  static constexpr working_matrices p3{
    { .5151158052f, .2411875877f, -.0010501055f, .2919851691f, .6922499407f,
      .0418803932f, .1570990403f, .0665624639f, .7840697333f },
    { 2.4040071964f, -.8422180414f, .0482060239f, -.9899332523f, 1.7988349199f,
      -.0974090025f, -.3976365924f, .0160403661f, 1.2740074396f }
  };
  switch (type)
    {
    case DT_COLORSPACE_SRGB:
    case DT_COLORSPACE_REC709:
      return working_profile (DT_COLORSPACE_LIN_REC709);
    case DT_COLORSPACE_PQ_REC2020:
    case DT_COLORSPACE_HLG_REC2020:
    case DT_COLORSPACE_SRGB_TRC_REC2020:
      return working_profile (DT_COLORSPACE_LIN_REC2020);
    case DT_COLORSPACE_PQ_P3:
    case DT_COLORSPACE_HLG_P3:
    case DT_COLORSPACE_DISPLAY_P3:
      return p3;
    case DT_COLORSPACE_ADOBERGB:
      return gamut_profile (color_gamut::adobe_rgb);
    default:
      return working_profile (type);
    }
}

std::optional<working_matrices>
delivery_primaries (const bound_target &target)
{
  if (target.model == color_model::cmyk)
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

std::array<float, 9>
matrix_between (const working_matrices &from, const working_matrices &to)
{
  return columns (product (matrix_of (to.from_xyz), matrix_of (from.to_xyz)));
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
