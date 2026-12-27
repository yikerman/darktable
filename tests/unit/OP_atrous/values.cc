/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/atrous/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

using namespace dt;
using ops::atrous_settings;

namespace
{
image_buffer
_stripes (int n, double scale)
{
  auto input = image_buffer::allocate (
      { -9, 3, n, n }, { color_model::lab, channel_role::alpha }, { scale });
  auto a = input.samples ();
  for (int y = 0; y < n; ++y)
    for (int x = 0; x < n; ++x)
      {
        const float sign = x % 2 ? -1 : 1;
        a[y, x, 0] = 95 + sign * 10;
        a[y, x, 1] = sign * 6;
        a[y, x, 2] = -sign * 8;
        a[y, x, 3] = float (x + y) / (2 * n);
      }
  return input;
}

void
_check (double value, double expected)
{
  if (!(std::abs (value - expected) < 1e-4))
    throw std::runtime_error ("expected " + std::to_string (expected)
                              + ", got " + std::to_string (value));
}

void
_bands (backend target, int n, double scale, int count, double finest)
{
  const auto input = _stripes (n, scale);
  const auto frame = input.bounds ();
  const auto run = [&] (const atrous_settings &p)
    {
      const auto result
          = cases::apply (p, input, target, memory_budget{ 8 * 1024 * 1024 });
      if (result.stats.target != target
          || int (result.stats.submitted) != count
          || result.pixels.bounds () != frame
          || result.pixels.grid () != input.grid ())
        throw std::runtime_error ("wrong backend, bands or frame");
      for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x)
          if (result.pixels.samples ()[y, x, 3] != input.samples ()[y, x, 3])
            throw std::runtime_error ("alpha changed");
      return result.pixels;
    };
  const auto middle = n / 2;
  const auto original = run ({});
  _check (original.samples ()[middle, middle, 0], 105);
  atrous_settings p;
  p.edges.y.fill (0);
  p.luma.y = p.luma.x;
  p.chroma.y.fill (.25f);
  const auto boosted = run (p);
  // the two parities each carry half of the binomial mask. with zero
  // sharpness the first residual is constant throughout the interior
  _check (boosted.samples ()[middle, middle, 0], 95 + 40 * finest * finest);
  _check (boosted.samples ()[middle, middle, 1], 1.5);
  _check (boosted.samples ()[middle, middle, 2], -2);
  p.mix = 0;
  const auto neutral = run (p);
  _check (neutral.samples ()[middle, middle, 0], 105);
  _check (neutral.samples ()[middle, middle, 2], -8);
  // reversing the mix also changes edge protection from zero to one
  const auto retained = std::tanh (.5);
  p.mix = -1;
  const auto inverted = run (p);
  _check (inverted.samples ()[middle, middle, 0],
          95 + 10 * retained
              + 40 * (1 - retained) * (1 - finest) * (1 - finest));
  _check (inverted.samples ()[middle, middle, 1],
          6 * retained + 13.5 * (1 - retained));
  p.mix = 1;
  p.luma_noise.y.fill (.5f);
  p.chroma_noise.y.fill (1);
  const auto denoised = run (p);
  const auto factor = std::exp2 (-7 * (1 - finest));
  _check (denoised.samples ()[middle, middle, 0],
          95 + (10 - 5 * factor) * 4 * finest * finest);
  _check (denoised.samples ()[middle, middle, 1],
          .25 * std::max (0., 6 - 20 * factor));
  _check (denoised.samples ()[middle, middle, 2],
          -.25 * std::max (0., 8 - 20 * factor));

  p = {};
  p.luma.y.fill (0);
  p.chroma.y.fill (0);
  p.edges.y.fill (1);
  const auto edge = run (p);
  // equal squared Lab distances of 400 give a ratio exp(-1) for the
  // opposite parity. every subsequent even stride stays within its parity
  _check (edge.samples ()[middle, middle, 0], 95 + 10 * retained);
  _check (edge.samples ()[middle, middle, 1], 6 * retained);
  _check (edge.samples ()[middle, middle, 2], -8 * retained);
  const int reach = count == 4 ? 30 : 2;
  if (cases::reach (p, n, n, scale) != reach
      || cases::scratch (p, 1, frame, scale) != (count == 4 ? 48 : 16))
    throw std::runtime_error ("wrong reach or scratch");
  const auto tile
      = input.crop (cases::needs (p, frame, { 0, 4, 2, 3 }, scale));
  const auto output = cases::apply (p, tile, target,
                                    memory_budget{ 8 * 1024 * 1024 }, frame);
  for (int y = 4; y < 7; ++y)
    for (int x = 0; x < 2; ++x)
      for (int c = 0; c < 4; ++c)
        _check (output.pixels (x, y, c), edge (x, y, c));
}
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto &spec = operation ("atrous");
  if (spec.order != 32 || spec.model != color_model::lab || spec.initial
      || spec.presets.size () != 16
      || defaults ("atrous") != operation_values (atrous_settings{}))
    return 1;
  for (const auto &choice : spec.presets)
    {
      edit image{};
      image.stack = { { instance_id{ 8 }, preset ("atrous", choice) } };
      if (*decode_edit (encode_edit (cases::valid (image))) != image)
        return 2;
    }
  const auto sharpen
      = preset ("atrous", spec.presets[1]).as<atrous_settings> ();
  _check (sharpen.luma.y.back (), .5 + 5. / 24);
  _check (sharpen.chroma_noise.y.back (), .25);
  const auto blur
      = preset ("atrous", spec.presets.back ()).as<atrous_settings> ();
  _check (blur.luma.y.back (), .5 + 1 / (19.2 * std::sqrt (std::acos (-1.))));
  _check (blur.luma_noise.y.back (), (blur.luma.y.back () - .5) / 4);
  atrous_settings p;
  p.luma.x[1] = .4f;
  if (valid_operation (p))
    return 3;
  p = {};
  p.chroma_noise.y.back () = 1.01f;
  if (valid_operation (p))
    return 4;
  p = {};
  p.edges.x[1] = .37f;
  p.mix = 2;
  _check (p.mixed ().edges (.6f), 0);
  if (!ops::atrous_scales (cases::frame_of ({ 0, 0, 1024, 7 })).empty ()
      || ops::atrous_scales (cases::frame_of ({ 0, 0, 4096, 4096 })).size ()
             != 8)
    return 5;
  const auto scales = [] (int n, double scale = 1.)
    { return ops::atrous_scales (cases::frame_of ({ 0, 0, n, n }, scale)); };
  // at scale one a positive span starts above 15, and a five-tap band
  // first fits at 5 * (1 + 2 sqrt(2)) = 19.142...
  for (int n : { 14, 15, 16, 19 })
    if (!scales (n).empty ())
      return 6;
  if (scales (20).size () != 1 || !scales (29, 2).empty ()
      || !scales (30, 2).empty () || scales (31, 2) != std::vector<float>{ 1 })
    return 7;
  _check (scales (20).at (0), 1 - .5 / std::log2 (1.5));
  const auto limit = 5 / (1 + std::sqrt (8.));
  if (!(scales (128, limit - .001).at (0) < 1)
      || scales (128, limit + .001).at (0) != 1
      || scales (128, 4.999).at (0) != 1 || scales (128, 5.001).at (0) != 1)
    return 8;
  const double span = std::log2 (12.3);
  _bands (target, 128, 1, 4, 1 - .5 / span);
  _bands (target, 32, .25, 1, 1 - (std::log2 (9.5) - .5) / span);
}
