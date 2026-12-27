/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_negadoctor_pick_cpu.h"
#include "kernels/negadoctor.h"
#include "ops/negadoctor/pick.h"
#include "runtime/operation.h"

#include <HalideBuffer.h>
#include <algorithm>

namespace dt::ops
{
image_buffer
negadoctor (device_chain &chain, const image_buffer &input,
            const negadoctor_settings &p, const operation_context &)
{
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  const auto base = p.substrate ();
  const auto &h = p.illuminant;
  const auto bias = [&] (int c) { return h[c] * p.offset * p.shadows[c]; };
  const float exposure = std::exp2 (p.ev);
  chain.submit (kernels::negadoctor, input, base[0], base[1], base[2],
                h[0] / p.dmax, h[1] / p.dmax, h[2] / p.dmax, bias (0),
                bias (1), bias (2), exposure, -exposure * (1 + p.black),
                p.gamma, p.soft_clip, output);
  return output;
}

using rgb = negadoctor_settings::rgb;

static rgb
_material (rgb v)
{
  for (auto &x : v)
    x = std::clamp (x, .00001f, 1.5f);
  return v;
}

rgb
film_swatch (const negadoctor_settings &p, film_pick pick)
{
  if (pick == film_pick::base)
    return p.substrate ();
  auto v = pick == film_pick::shadows ? p.shadows : p.illuminant;
  const float scale = 2 - std::ranges::min (v);
  for (auto &x : v)
    x = scale == 0 ? 1.f : (2 - x) / scale;
  return v;
}

negadoctor_settings
choose_film_color (negadoctor_settings p, film_pick pick, rgb v)
{
  if (pick == film_pick::base)
    p.base = _material (v);
  else
    {
      const float scale = 2 - std::ranges::max (v);
      for (auto &x : v)
        x = (2 - x) / scale;
      (pick == film_pick::shadows ? p.shadows : p.illuminant) = v;
    }
  return p;
}

negadoctor_settings
sample_film (negadoctor_settings p, film_pick pick, const picker_values &area)
{
  const auto &v
      = pick == film_pick::dmax || pick == film_pick::exposure  ? area.minimum
        : pick == film_pick::offset || pick == film_pick::black ? area.maximum
                                                                : area.mean;
  const auto &b = p.base, &l = p.shadows, &h = p.illuminant;
  Halide::Runtime::Buffer<float, 1> x (10);
  if (dt_hl_negadoctor_pick_cpu (v[0], v[1], v[2], b[0], b[1], b[2], l[0],
                                 l[1], l[2], h[0], h[1], h[2], p.dmax,
                                 p.offset, p.black, x))
    throw std::runtime_error ("could not measure film");
  switch (pick)
    {
    case film_pick::base:
      p.base = _material (v);
      break;
    case film_pick::shadows:
    case film_pick::illuminant:
      {
        const int first = pick == film_pick::shadows ? 0 : 3;
        rgb gains{};
        for (int c = 0; c < 3; ++c)
          {
            if (!std::isfinite (x (first + c)))
              return p;
            gains[c] = std::clamp (x (first + c), .25f, 2.f);
          }
        (pick == film_pick::shadows ? p.shadows : p.illuminant) = gains;
        break;
      }
    case film_pick::dmax:
      p.dmax = std::clamp (x (6), .1f, 6.f);
      break;
    case film_pick::offset:
      p.offset = std::clamp (x (7), -1.f, 1.f);
      break;
    case film_pick::black:
      p.black = std::clamp (x (8), -.5f, .5f);
      break;
    case film_pick::exposure:
      if (std::isfinite (x (9)))
        p.ev = x (9);
      break;
    }
  return p;
}
}
