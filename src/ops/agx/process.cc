/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/agx.h"
#include "ops/agx/curve.h"
#include "ops/custom_primaries.h"
#include "runtime/operation.h"

#include <limits>
#include <utility>

namespace dt::ops
{
static working_matrices
_base (agx_base choice, const operation_context &context)
{
  switch (choice)
    {
    case agx_base::output:
      return delivery_primaries (*context.delivery)
          .value_or (working_profile (DT_COLORSPACE_LIN_REC2020));
    case agx_base::working:
      return working_profile (context.working);
    case agx_base::rec2020:
      return working_profile (DT_COLORSPACE_LIN_REC2020);
    case agx_base::display_p3:
      return output_primaries (DT_COLORSPACE_DISPLAY_P3);
    case agx_base::adobe_rgb:
      return gamut_profile (color_gamut::adobe_rgb);
    case agx_base::srgb:
      return gamut_profile (color_gamut::srgb);
    }
  std::unreachable ();
}

image_buffer
agx (device_chain &chain, const image_buffer &input, const agx_settings &p,
     const operation_context &context)
{
  const auto &work = working_profile (context.working);
  const auto base = _base (p.primaries.base, context);
  const primary_triangle triangle (base);
  auto primaries = p.primaries;
  if (primaries.disabled)
    primaries = agx_primaries::neutral ();
  else if (primaries.reverse)
    primaries.set_from_above ();
  std::array<primary_xy, 3> before, after;
  for (std::size_t i = 0; i < 3; ++i)
    {
      before[i] = triangle.rotated (i, primaries.rotation[i],
                                    1. - primaries.inset[i]);
      after[i]
          = triangle.rotated (i, primaries.reversal * primaries.unrotation[i],
                              1. - primaries.boost * primaries.outset[i]);
    }
  const auto rgb = primary_matrix (before, triangle.whitepoint ());
  const auto to_base = matrix_of (base.from_xyz);
  const auto into = product (to_base, matrix_of (work.to_xyz));
  const auto outbound
      = product (to_base, primary_matrix (after, triangle.whitepoint ()));
  const auto a = columns (into), b = columns (product (to_base, rgb)),
             c
             = columns (product (inverse (into), primary_inverse (outbound)));
  const auto &y = rgb.v[1].n;
  const agx_curve curve (p, context.delivery->settings.peak
                                / DT_HDR_REFERENCE_WHITE_NITS);
  const auto &t = curve.toe, &s = curve.shoulder;
  const bool look
      = p.brightness != 1 || p.slope != 1 || p.saturation != 1 || p.lift != 0;
  const float power = p.brightness < 1
                          ? 1 / std::sqrt (std::max (p.brightness, 1e-6f))
                          : 1 / p.brightness;
  // leave room for Y + saturation * (value - Y), then for each row
  // of the outbound matrix. the extra factor of two covers rounding
  constexpr double limit = std::numeric_limits<float>::max () / 2.;
  const double y_norm = std::abs (y[0]) + std::abs (y[1]) + std::abs (y[2]);
  // built-in profiles share D50. a singular primary basis maps to zero
  const bool neutral_axis = y_norm > 0
                            && (p.primaries.base != agx_base::output
                                || !context.delivery->profile);
  const float look_limit
      = limit / std::max (1., y_norm + p.saturation * (1 + y_norm));
  double norm = 1;
  for (int i = 0; i < 3; ++i)
    norm = std::max (norm, std::abs (double (c[i])) + std::abs (c[i + 3])
                               + std::abs (c[i + 6]));
  const float linear_limit = limit / norm;
  const float lift = std::max (p.lift, std::nextafter (-1.f, 0.f));
  return invoke_image (
      chain, input.bounds (), input.format (), input.grid (), kernels::agx,
      input, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], b[0], b[1],
      b[2], b[3], b[4], b[5], b[6], b[7], b[8], c[0], c[1], c[2], c[3], c[4],
      c[5], c[6], c[7], c[8], float (y[0]), float (y[1]), float (y[2]),
      int (neutral_axis), p.black_ev, p.range (), curve.gamma, curve.slope,
      curve.intercept, curve.black, curve.white, t.x, t.y, t.scale, t.power,
      t.asymptote, s.asymptote, int (t.fallback), t.coefficient, t.exponent,
      s.x, s.y, s.scale, s.power, int (s.fallback), s.coefficient, s.exponent,
      int (look), p.slope, lift, power, look_limit, linear_limit, p.saturation,
      p.preserve_hue, curve.headroom, p.hdr_purity, curve.log_min,
      curve.pivot_x, curve.pivot_y, curve.hdr_toe, curve.hdr_shoulder);
}
}
