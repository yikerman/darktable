/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/colorequal.h"
#include "kernels/colorequal_guided.h"
#include "kernels/colorequal_hsb.h"
#include "kernels/colorequal_input.h"
#include "kernels/colorequal_prefilter.h"
#include "kernels/colorequal_range.h"
#include "kernels/picker_blur.h"
#include "kernels/picker_jz.h"
#include "ops/colorequal/readings.h"
#include "runtime/gamut.h"
#include "runtime/gaussian.h"
#include "runtime/matrix.h"
#include "runtime/point.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
namespace
{
struct sampling
{
  int width, height;
  float radius;
  sampling (pixel_rect area, float sigma)
  {
    const int factor = std::clamp (std::floor (sigma - 1.5f), 1.f, 4.f);
    width = std::max (1, area.width / factor);
    height = std::max (1, area.height / factor);
    radius = std::max (.2f, sigma / factor);
  }
};

struct guidance
{
  gamut_table weights
      = std::make_shared<Halide::Runtime::Buffer<float>> (8193);
  float white, threshold, scale;
  std::array<float, 8> smooth;
  image_buffer luv;

  guidance (device_chain &chain, const image_buffer &image,
            const colorequal_settings &p, const operation_context &context)
      : scale (image.grid ().scale),
        smooth (gaussian_coefficients (std::max (.5f, scale))),
        luv (chain.allocate (image.bounds (), image.format (), image.grid ()))
  {
    const float y = std::exp2 (p.white_level * .631651345306265f);
    white = 2.098883786377f * y / (y + 1.12426773749357f);
    threshold = -.015f + 7.5f * p.threshold * p.threshold;
    for (int i = 0; i <= 8192; ++i)
      (*weights) (i)
          = 1.
            / (1. + std::exp ((-60. - 40. * p.contrast) * (i - 4096) / 8192.));
    const auto m = columns (working_to_d65 (context.working));
    const sampling grid (image.bounds (), .5f * p.chroma_size * scale);
    const auto hue = gaussian_coefficients (grid.radius);
    chain.submit (p.use_filter ? kernels::colorequal_prefilter
                               : kernels::colorequal_input,
                  image, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8],
                  weights, threshold, smooth[0], smooth[1], smooth[2],
                  smooth[3], smooth[4], smooth[5], smooth[6], smooth[7],
                  grid.width, grid.height, 1e-5f, hue[0], hue[1], hue[2],
                  hue[3], hue[4], hue[5], hue[6], hue[7], luv);
  }
};
}

image_buffer
colorequal (device_chain &chain, const image_buffer &image,
            const colorequal_settings &p, const operation_context &context)
{
  const guidance guide (chain, image, p, context);
  const auto &s = guide.smooth;
  const sampling grid (image.bounds (), .5f * p.param_size * guide.scale);
  const auto a = gaussian_coefficients (grid.radius);
  const auto b = gaussian_coefficients (.1f * grid.radius);
  const auto m = columns (working_from_d65 (context.working));
  const auto &gamut
      = gamut_boundary (context.working, saturation_formula::ucs);
  const auto maximum = 1.f + std::max (0.f, std::ranges::max (p.curves[2]));
  const float shift
      = guide.threshold
        + .01f * maximum * std::min (5.f, std::sqrt (p.param_size));
  const float gradient = 4.f * std::sqrt (maximum) * guide.scale * guide.scale;
  std::array<gamut_table, 3> curves;
  for (int c = 0; c < 3; ++c)
    {
      curves[c] = std::make_shared<Halide::Runtime::Buffer<float>> (512);
      std::ranges::copy (p.interpolate (c), curves[c]->data ());
    }
  int display = 0;
  if (context.view)
    {
      const auto &view = context.view->as<colorequal_view> ();
      display = 1 + view.channel + (view.weighting ? 4 : 0);
    }
  return invoke_image (
      chain, image.bounds (), image.format (), image.grid (),
      p.use_filter ? kernels::colorequal_guided : kernels::colorequal, image,
      guide.luv, guide.white, curves[0], curves[1], curves[2], gamut, m[0],
      m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], 2.f, 8.f, display,
      int (p.use_filter), guide.weights, guide.threshold, shift, gradient,
      grid.width, grid.height, 1e-6f, a[0], a[1], a[2], a[3], a[4], a[5], a[6],
      a[7], b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], s[0], s[1], s[2],
      s[3], s[4], s[5], s[6], s[7]);
}

static colorequal_hsb
_read (device_chain &chain, const image_buffer &luv, float white, int x, int y)
{
  auto value = chain.array<float> ({ 3 });
  chain.submit (kernels::colorequal_hsb, luv, white, x, y, value);
  chain.read_host (value);
  return { (*value) (0), (*value) (1), (*value) (2) };
}

colorequal_hsb
colorequal_cursor (device_chain &chain, const image_buffer &image,
                   const colorequal_settings &p,
                   const operation_context &context, int x, int y)
{
  if (!contains (image.bounds (), { x, y, 1, 1 }))
    throw std::invalid_argument ("cursor outside the image");
  const guidance guide (chain, image, p, context);
  return _read (chain, guide.luv, guide.white, x, y);
}

typed_settings
colorequal_analyze (device_chain &chain, const image_buffer &image,
                    const bound_operation &op,
                    const operation_context &context,
                    const memory_budget &budget, std::stop_token stop)
{
  auto scratch = op.memory (context.frame);
  // the chain charges the Luv plane and keeps it charged after publication
  scratch.managed_bytes_per_pixel = 0;
  const auto bounds = image.bounds ();
  const auto held = budget.reserve (
      scratch.bytes (std::size_t (bounds.width) * bounds.height), stop);
  const guidance guide (chain, image, op.settings.as<colorequal_settings> (),
                        context);
  chain.read_host (guide.luv);
  return typed_settings (colorequal_preview{ guide.luv, guide.white });
}

std::optional<colorequal_hsb>
colorequal_preview::at (pixel_point point) const
{
  const auto x = std::floor (point.x + .5), y = std::floor (point.y + .5);
  const auto bounds = luv.bounds ();
  if (!(x >= bounds.x && x < bounds.x + bounds.width && y >= bounds.y
        && y < bounds.y + bounds.height))
    return {};
  device_stats stats{ backend::cpu };
  device_chain host (stats, memory_budget (3 * sizeof (float)), {});
  return _read (host, luv, white, int (x), int (y));
}

std::optional<colorequal_pick>
colorequal_hues (device_chain &chain, const image_buffer &image,
                 const operation_context &context, pixel_rect area)
{
  area.validate ();
  if (!contains (image.bounds (), area))
    throw std::invalid_argument ("selection outside the image");
  const auto smooth
      = invoke_image (chain, area, image.format (), image.grid (),
                      kernels::picker_blur, image);
  const auto &m = working_profile (context.working).to_xyz;
  auto rows = chain.array<float> ({ 4, 4, area.height });
  rows->set_min (0, 0, area.y);
  chain.submit (kernels::picker_jz, smooth, area.x, area.width, m[0], m[1],
                m[2], m[3], m[4], m[5], m[6], m[7], m[8], rows);
  auto hue = chain.array<float> ({ 4 });
  chain.submit (kernels::colorequal_range, rows, hue);
  chain.read_host (hue);
  if ((*hue) (3) < .0001f)
    return {};
  return colorequal_pick{ (*hue) (0), (*hue) (1), (*hue) (2) };
}
}
