/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/sigmoid_channels.h"
#include "kernels/sigmoid_ratio.h"
#include "ops/custom_primaries.h"
#include "ops/sigmoid/settings.h"
#include "runtime/matrix.h"
#include "runtime/operation.h"
#include "runtime/point.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>
#include <utility>

namespace dt
{
sigmoid_curve
prepare_sigmoid (const bound_target &target, const sigmoid_settings &s)
{
  constexpr double grey = .1845;
  // for a zero-fog sigmoid the derivative at grey is
  // film * paper * (1 - (grey / white)^(1 / paper)). hold that slope fixed.
  const double white = std::min (
      16.f, s.white * (target.settings.peak / DT_HDR_REFERENCE_WHITE_NITS));
  const double paper = std::pow (5., -s.skew);
  const double relation = std::expm1 (std::log (white / grey) / paper);
  const double film
      = s.contrast * (1 - grey) * (1 + relation) / (paper * relation);
  const double fog
      = s.black == 0
            ? 0
            : grey
                  / std::expm1 (
                      std::log (std::expm1 (std::log (white / s.black) / paper)
                                / relation)
                      / film);
  return { float (white), float (relation), float (fog),
           float (film),  float (paper),    s.black };
}

namespace ops
{
namespace
{
const working_matrices &
_base (sigmoid_primaries base, const working_matrices &working)
{
  switch (base)
    {
    case sigmoid_primaries::working:
      return working;
    case sigmoid_primaries::rec2020:
      return working_profile (DT_COLORSPACE_LIN_REC2020);
    case sigmoid_primaries::display_p3:
      return output_primaries (DT_COLORSPACE_DISPLAY_P3);
    case sigmoid_primaries::adobe_rgb:
      return gamut_profile (color_gamut::adobe_rgb);
    case sigmoid_primaries::srgb:
      return working_profile (DT_COLORSPACE_LIN_REC709);
    }
  std::unreachable ();
}

cmsMAT3
_adjusted (const primary_triangle &base, const sigmoid_settings &p,
           double attenuation)
{
  return primary_matrix (
      { base.rotated (0, p.red_rotation, 1 - attenuation * p.red_inset),
        base.rotated (1, p.green_rotation, 1 - attenuation * p.green_inset),
        base.rotated (2, p.blue_rotation, 1 - attenuation * p.blue_inset) },
      base.whitepoint ());
}
}

image_buffer
sigmoid (device_chain &chain, const image_buffer &input,
         const sigmoid_settings &p, const operation_context &context)
{
  const auto curve = prepare_sigmoid (*context.delivery, p);
  if (p.method == sigmoid_method::rgb_ratio)
    return invoke_image (chain, input.bounds (), input.format (),
                         input.grid (), kernels::sigmoid_ratio, input,
                         curve.white, curve.relation, curve.fog,
                         curve.film_power, curve.paper_power, curve.black);

  const auto &working = working_profile (context.working);
  const auto &base = _base (p.base, working);
  const auto to_base = matrix_between (working, base);
  const primary_triangle triangle (base);
  const auto from_base = matrix_of (base.from_xyz);
  const auto rendering
      = columns (product (from_base, _adjusted (triangle, p, 1)));
  const auto from_rendering = primary_inverse (
      product (from_base, _adjusted (triangle, p, p.purity)));
  const auto to_working = columns (
      product (matrix_of (matrix_between (base, working)), from_rendering));
  return std::apply (
      [&] (auto... coefficient)
        {
          return invoke_image (chain, input.bounds (), input.format (),
                               input.grid (), kernels::sigmoid_channels, input,
                               curve.white, curve.relation, curve.fog,
                               curve.film_power, curve.paper_power,
                               curve.black, p.hue, coefficient...);
        },
      std::tuple_cat (to_base, rendering, to_working));
}
}
}
