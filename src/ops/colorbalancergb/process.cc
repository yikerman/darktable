/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_colorbalancergb_params_cpu.h"
#include "dt_hl_jz_gamut_cpu.h"
#include "dt_hl_ucs_gamut_cpu.h"
#include "kernels/colorbalancergb_jz.h"
#include "kernels/colorbalancergb_ucs.h"
#include "ops/colorbalancergb/settings.h"
#include "runtime/matrix.h"
#include "runtime/operation.h"
#include "runtime/point.h"

#include <cmath>
#include <numbers>

namespace dt::ops
{
namespace
{
// CAT16 and CIE 2006, common/chromatic_adaptation.h and
// common/colorspaces_inline_conversions.h:989
constexpr cmsMAT3 d65{ { { { .989466254, -.0400304626, .0440530317 } },
                         { { -.00540518733, 1.00666069, -.00175551955 } },
                         { { -.000403920992, .015076803, 1.30210211 } } } };
constexpr cmsMAT3 lms{ { { { .257085, .859943, -.031061 } },
                         { { -.394427, 1.1758, .106423 } },
                         { { .064856, -.07625, .559067 } } } };

cmsMAT3
_to_xyz (dt_colorspaces_color_profile_type_t working)
{
  return product (d65, matrix_of (working_profile (working).to_xyz));
}

using table = std::shared_ptr<Halide::Runtime::Buffer<float>>;
table
_gamut (dt_colorspaces_color_profile_type_t working, bool jz)
{
  const auto m = columns (_to_xyz (working));
  auto lut = std::make_shared<Halide::Runtime::Buffer<float>> (512);
  const auto build = jz ? dt_hl_jz_gamut_cpu : dt_hl_ucs_gamut_cpu;
  if (build (m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8],
             lut->raw_buffer ()))
    throw std::runtime_error ("cannot prepare working gamut");
  return lut;
}

const table &
_boundary (dt_colorspaces_color_profile_type_t working, bool jz)
{
  // one immutable boundary per working profile and uniform space
  switch (working)
    {
    case DT_COLORSPACE_LIN_REC709:
      {
        static const table ucs = _gamut (DT_COLORSPACE_LIN_REC709, false);
        if (!jz)
          return ucs;
        static const table legacy = _gamut (DT_COLORSPACE_LIN_REC709, true);
        return legacy;
      }
    case DT_COLORSPACE_LIN_REC2020:
      {
        static const table ucs = _gamut (DT_COLORSPACE_LIN_REC2020, false);
        if (!jz)
          return ucs;
        static const table legacy = _gamut (DT_COLORSPACE_LIN_REC2020, true);
        return legacy;
      }
    case DT_COLORSPACE_PROPHOTO_RGB:
      {
        static const table ucs = _gamut (DT_COLORSPACE_PROPHOTO_RGB, false);
        if (!jz)
          return ucs;
        static const table legacy = _gamut (DT_COLORSPACE_PROPHOTO_RGB, true);
        return legacy;
      }
    default:
      broken_contract ("invalid working space");
    }
}
}

std::array<float, 9>
balance_to_lms (dt_colorspaces_color_profile_type_t working)
{
  return columns (product (lms, _to_xyz (working)));
}

image_buffer
colorbalancergb (device_chain &chain, const image_buffer &input,
                 const colorbalancergb_settings &p,
                 const operation_context &context)
{
  const auto a = balance_to_lms (context.working);
  const auto b = columns (product (
      matrix_of (working_profile (context.working).from_xyz), inverse (d65)));
  const bool jz = p.formula == saturation_formula::jzazbz;
  const auto &gamut = _boundary (context.working, jz);
  const auto [shadow, highlight, pivot] = p.mask_parameters ();
  const float angle = p.hue_angle * std::numbers::pi_v<float> / 180;
  const float white = std::exp2 (p.white_fulcrum);
  const float y = std::pow (white, .631651345306265f);
  const float lightness = 2.098883786377f * y / (y + 1.12426773749357f);

  std::array<float, 12> grade{};
  Halide::Runtime::Buffer<float, 2> parameters (grade.data (), 3, 4);
  if (dt_hl_colorbalancergb_params_cpu (
          p.global_Y, p.shadows_Y, p.midtones_Y, p.highlights_Y, p.global_C,
          p.shadows_C, p.midtones_C, p.highlights_C, p.global_H, p.shadows_H,
          p.midtones_H, p.highlights_H, parameters))
    throw std::runtime_error ("cannot prepare color balance");

  const auto view = context.view ? context.view->as<colorbalancergb_view> ()
                                 : colorbalancergb_view{};
  const auto bounds = context.frame.bounds;
  return invoke_image (
      chain, input.bounds (), input.format (), input.grid (),
      jz ? kernels::colorbalancergb_jz : kernels::colorbalancergb_ucs, input,
      gamut, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], b[0], b[1],
      b[2], b[3], b[4], b[5], b[6], b[7], b[8], grade[0], grade[1], grade[2],
      grade[3], grade[4], grade[5], grade[6], grade[7], grade[8], grade[9],
      grade[10], grade[11], 1.f / std::max (1.f + p.midtones_Y, 1e-7f), shadow,
      highlight, pivot, white, std::max (p.gray_fulcrum, 1e-9f),
      1.f + p.contrast, lightness, std::cos (angle), std::sin (angle),
      p.vibrance, p.chroma_global, p.saturation_global, p.brilliance_global,
      p.chroma_shadows, p.chroma_midtones, p.chroma_highlights,
      p.saturation_shadows, p.saturation_midtones, p.saturation_highlights,
      p.brilliance_shadows, p.brilliance_midtones, p.brilliance_highlights,
      context.view ? view.mask : 0, view.size, bounds.x, bounds.y,
      view.first[0], view.first[1], view.first[2], view.second[0],
      view.second[1], view.second[2]);
}
}
