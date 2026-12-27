/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/lut3d.h"
#include "runtime/operation.h"
#include "runtime/point.h"
#include "settings.h"

namespace dt::ops
{
static const working_matrices &
_profile (lut3d_settings::space space)
{
  using enum lut3d_settings::space;
  switch (space)
    {
    case srgb:
    case rec709:
    case linear709:
      return working_profile (DT_COLORSPACE_LIN_REC709);
    case adobe:
      return gamut_profile (color_gamut::adobe_rgb);
    case linear2020:
      return working_profile (DT_COLORSPACE_LIN_REC2020);
    case prophoto:
      return working_profile (DT_COLORSPACE_PROPHOTO_RGB);
    }
  std::unreachable ();
}

image_buffer
lut3d (device_chain &chain, const image_buffer &input, const lut3d_settings &p,
       const operation_context &context)
{
  if (!p.cube)
    return input;
  const auto &work = working_profile (context.working),
             &lut = _profile (p.colorspace);
  constexpr std::array<float, 9> identity{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  const auto a = &work == &lut ? identity : matrix_between (work, lut);
  const auto b = &work == &lut ? identity : matrix_between (lut, work);
  const auto &asset = context.assets->at (*p.cube);
  auto cube = std::make_shared<Halide::Runtime::Buffer<float>> (
      3, p.level, p.level, p.level);
  unpack_lut3d (asset, { cube->data (), cube->number_of_elements () });
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::lut3d, input, cube, int (p.interpolation),
                       int (p.colorspace), a[0], a[1], a[2], a[3], a[4], a[5],
                       a[6], a[7], a[8], b[0], b[1], b[2], b[3], b[4], b[5],
                       b[6], b[7], b[8]);
}
}
