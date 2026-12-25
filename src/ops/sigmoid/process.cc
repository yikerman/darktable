/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/sigmoid_ratio.h"
#include "ops/sigmoid/settings.h"
#include "runtime/operation.h"

#include <algorithm>
#include <cmath>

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
image_buffer
sigmoid (device_chain &chain, const image_buffer &input,
         const sigmoid_settings &p, const operation_context &context)
{
  const auto curve = prepare_sigmoid (*context.delivery, p);
  return invoke_image (&chain, input.bounds (), input.format (), input.grid (),
                       kernels::sigmoid_ratio, input, curve.white,
                       curve.relation, curve.fog, curve.film_power,
                       curve.paper_power, curve.black);
}
}
}
