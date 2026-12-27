/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "color.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
using dt::RGB;

static Expr
_average (const RGB &v)
{
  return (v[0] + v[1] + v[2]) * (1.f / 3.f);
}

static RGB
_desaturate_negative (const RGB &v)
{
  const Expr mean = max (_average (v), 0.f);
  const Expr low = min (v[0], min (v[1], v[2]));
  const Expr saturation = select (low < 0.f, -mean / (low - mean), 1.f);
  RGB result;
  for (int i = 0; i < 3; i++)
    result[i] = mean + saturation * (v[i] - mean);
  return result;
}

struct Curve
{
  Expr white, relation, fog, film_power, paper_power, black;

  Expr
  operator() (Expr value) const
  {
    // normalize at middle gray before exponentiation. raising both terms
    // first can overflow or underflow even when the ratio is near one.
    const Expr density = fog + max (value, 0.f);
    // the power of a dark sample without fog exceeds a float, and Halide's
    // approximation then gives white. where it would come near, the curve is
    // below 1e-6 anyway
    const Expr least = (fog + .1845f)
                       * exp ((log (max (relation, 1.f)) - 80.f) / film_power);
    const Expr inverse
        = pow ((fog + .1845f) / max (density, least), film_power);
    // at low contrast the fog that defines black can be subnormal and
    // flush to zero on the device
    return select (density == fog, black,
                   white
                       * pow (1.f / (1.f + relation * inverse), paper_power));
  }
};

class SigmoidRatio : public Generator<SigmoidRatio>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> white{ "white" }, relation{ "relation" }, fog{ "fog" };
  Input<float> film_power{ "film_power" }, paper_power{ "paper_power" },
      black{ "black" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Curve curve{ white, relation, fog, film_power, paper_power, black };
    const RGB rgb = _desaturate_negative (
        { input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    const Expr luma = _average (rgb);
    const Expr mapped = curve (luma);
    RGB scaled;
    for (int i = 0; i < 3; i++)
      scaled[i] = select (luma > 1e-9f, (mapped / luma) * rgb[i], mapped);

    // the mean lies between them, also for a gray whose channels are rounded
    const Expr low = min (mapped, scaled[0], scaled[1], scaled[2]);
    const Expr high = max (mapped, scaled[0], scaled[1], scaled[2]);
    constexpr float eps = 1e-6f;
    const Expr border = max (min ((white - mapped) / (high - mapped + eps),
                                  (black - mapped) / (low - mapped - eps)),
                             0.f);
    const Expr chroma = min ((mapped - low) / (mapped + eps), 1.f);
    const Expr adjustment = 1.f / (chroma * border + eps);
    const Expr h = 2.f * chroma / (1.f - chroma * chroma + eps) * adjustment;
    const Expr factor = h / (1.f + sqrt (h * h + 1.f)) * border;
    RGB result;
    for (int i = 0; i < 3; i++)
      result[i] = mapped + factor * (scaled[i] - mapped);
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

static RGB
_preserve_hue (const RGB &v, const Curve &curve, Expr hue)
{
  // sort before applying the same curve to each component. The inverse
  // permutation favors red for a tied maximum and blue for a tied minimum
  const Expr low = min (v[0], min (v[1], v[2]));
  const Expr high = max (v[0], max (v[1], v[2]));
  const Expr mid = max (min (v[0], v[1]), min (max (v[0], v[1]), v[2]));
  const Expr mapped_low = curve (low), mapped_mid = curve (mid),
             mapped_high = curve (high);
  const Expr chroma = high - low;
  const Expr t = select (chroma != 0.f, (mid - low) / chroma, 0.f);
  const Expr naive = (1.f - hue) * mapped_mid
                     + hue * (mapped_low + (mapped_high - mapped_low) * t);
  const Expr weight = select (low + mid != 0.f, 2.f * low / (low + mid), 0.f);
  const Expr energy = weight * (mapped_low + mapped_mid + mapped_high)
                      + (1.f - weight) * (mapped_low + naive + mapped_high);

  const Expr keep_high = naive <= mapped_mid;
  const Expr fixed = select (keep_high, mapped_high, mapped_low);
  const Expr fraction = select (keep_high, 1.f - t, t);
  const Expr target = (1.f - fraction) * fixed + fraction * (energy - fixed);
  const Expr corrected
      = ((1.f - hue) * mapped_mid + hue * target) / (1.f + hue * fraction);
  const Expr other = energy - fixed - corrected;
  const Expr lo = select (keep_high, other, mapped_low);
  const Expr hi = select (keep_high, mapped_high, other);
  const Expr red_high = v[0] >= v[1] && v[0] >= v[2];
  const Expr green_high = v[1] > v[0] && v[1] >= v[2];
  const Expr red_low = v[0] < v[1] && v[0] < v[2];
  const Expr green_low = v[1] <= v[0] && v[1] < v[2];
  return { select (red_high, hi, red_low, lo, corrected),
           select (green_high, hi, green_low, lo, corrected),
           select (!red_high && !green_high, hi, !red_low && !green_low, lo,
                   corrected) };
}

class SigmoidChannels : public Generator<SigmoidChannels>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> white{ "white" }, relation{ "relation" }, fog{ "fog" };
  Input<float> film_power{ "film_power" }, paper_power{ "paper_power" },
      black{ "black" }, hue{ "hue" };
  Input<float[9]> to_base{ "to_base" }, to_rendering{ "to_rendering" },
      to_pipe{ "to_pipe" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Curve curve{ white, relation, fog, film_power, paper_power, black };
    const RGB base = dt::transform (
        to_base, { input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    const RGB rendering
        = dt::transform (to_rendering, _desaturate_negative (base));
    const RGB result
        = dt::transform (to_pipe, _preserve_hue (rendering, curve, hue));
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (SigmoidChannels, dt_sigmoid_channels)
HALIDE_REGISTER_GENERATOR (SigmoidRatio, dt_sigmoid_ratio)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
