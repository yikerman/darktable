/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_satcurve_guide_cpu.h"
#include "kernels/satcurve_histogram.h"
#include "kernels/satcurvergb_guided.h"
#include "kernels/satcurvergb_jz.h"
#include "kernels/satcurvergb_ucs.h"
#include "ops/satcurvergb/measure.h"
#include "ops/satcurvergb/settings.h"
#include "runtime/matrix.h"
#include "runtime/operation.h"

namespace dt::ops
{
namespace
{
// UCS lightness of Y = 1
constexpr float white = 2.098883786377f / (1.f + 1.12426773749357f);
constexpr int resolution = 256;

auto
_table (const curve_points &points)
{
  auto table = std::make_shared<Halide::Runtime::Buffer<float>> (resolution);
  sample_curve (points, interpolation::monotone_hermite,
                { table->data (), resolution });
  return table;
}
}

typed_settings
satcurvergb_report (device_chain &chain, const image_buffer &input,
                    const satcurvergb_settings &p,
                    const operation_context &context)
{
  return typed_settings (
      saturation_histogram (chain, input, context.working, p.formula));
}

image_buffer
satcurvergb (device_chain &chain, const image_buffer &input,
             const satcurvergb_settings &p, const operation_context &context)
{
  if (context.reading)
    *context.reading = satcurvergb_report (chain, input, p, context);
  const auto sat = _table (p.saturation), bri = _table (p.brilliance);
  const auto neutral = [] (const curve_points &points, const auto &table)
    {
      return points.size () == 2 && (*table) (0) == .5f
             && (*table) (resolution - 1) == .5f;
    };
  if (!context.view && neutral (p.saturation, sat)
      && neutral (p.brilliance, bri))
    return input;
  const auto &gamut = gamut_boundary (context.working, p.formula);
  const auto a = columns (working_to_d65 (context.working)),
             b = columns (working_from_d65 (context.working));
  const auto render = [&] (const auto &kernel, auto... filter)
    {
      return invoke_image (
          chain, input.bounds (), input.format (), input.grid (), kernel,
          input, gamut, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8],
          white, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], sat,
          bri, int (context.view != nullptr), filter...);
    };
  if (const int radius = p.radius ())
    return render (
        kernels::satcurvergb_guided, radius,
        std::max (.01f, p.gf_feathering * .01f),
        std::max (0.f, p.gf_protect_center - .5f * p.gf_protect_width),
        std::min (.5f, p.gf_protect_center + .5f * p.gf_protect_width),
        p.noise_protection);
  return render (p.formula == saturation_formula::ucs
                     ? kernels::satcurvergb_ucs
                     : kernels::satcurvergb_jz);
}

scope_counts
saturation_histogram (device_chain &chain, const image_buffer &input,
                      dt_colorspaces_color_profile_type_t working,
                      saturation_formula formula)
{
  const auto m = columns (working_to_d65 (working));
  const auto table = chain.array<std::uint32_t> ({ 4 * scope_counts::bins });
  chain.submit (kernels::satcurve_histogram, input,
                gamut_boundary (working, formula), m[0], m[1], m[2], m[3],
                m[4], m[5], m[6], m[7], m[8], white, int (formula), table);
  chain.read_host (table);
  return { 1, { table, table->data () } };
}

std::array<float, 3>
picked_saturation (const picker_values &sample,
                   dt_colorspaces_color_profile_type_t working,
                   saturation_formula formula)
{
  const auto m = columns (working_to_d65 (working));
  auto rgb = Halide::Runtime::Buffer<float, 3>::make_interleaved (3, 1, 4);
  const std::array values{ sample.mean, sample.minimum, sample.maximum };
  for (int i = 0; i < 3; ++i)
    std::ranges::copy (values[i], &rgb (i, 0, 0));
  std::array<float, 3> result{};
  Halide::Runtime::Buffer<float, 1> output (result.data (), 3);
  auto table = *gamut_boundary (working, formula);
  if (dt_hl_satcurve_guide_cpu (rgb, table, m[0], m[1], m[2], m[3], m[4], m[5],
                                m[6], m[7], m[8], white, int (formula),
                                output))
    throw std::runtime_error ("cannot measure saturation");
  return result;
}
}
