/*
    This file is part of darktable,
    Copyright (C) 2021-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gaussian.h"
#include "model_grid.h"
#include "pointwise.h"
#include <cfloat>
#include <variant>

namespace
{
using namespace Halide;

Expr
_ev (Expr value)
{
  return log (max (value, 1e-6f)) / std::log (2.f);
}

struct Manifolds
{
  Func high, low;
};

// a fringe pairs the guide from one side of an edge with the color
// from the other side. Favor the ratio predicted by the nearer guide
Expr
_confidence (const Manifolds &prior, Func source, Var x, Var y)
{
  const Expr guide = _ev (source (x, y, 0));
  const Expr low = _ev (prior.low (x, y, 0)),
             high = _ev (prior.high (x, y, 0));
  const Expr nearer_low = abs (guide - low) < abs (guide - high);
  const Expr nearest = select (nearer_low, low, high);
  Expr weight = 1.f;
  for (int i : { 1, 2 })
    {
      const Expr color = _ev (source (x, y, i));
      const Expr a = _ev (prior.low (x, y, i)), b = _ev (prior.high (x, y, i));
      const auto likelihood = [&] (Expr prediction)
        {
          const Expr distance = abs ((guide - color) - (nearest - prediction));
          return .2f + 1.f / max (distance, .1f);
        };
      weight *= likelihood (select (nearer_low, a, b))
                / likelihood (select (nearer_low, b, a));
    }
  return weight;
}

template <bool Refine>
class CACorrectRGB : public Generator<CACorrectRGB<Refine>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<int> guide{ "guide" }, mode{ "mode" };
  GeneratorInput<float> safety{ "safety" };
  dt::ModelGrid grid;
  using Coarse = std::conditional_t<Refine, dt::Gaussian, std::monostate>;
  Coarse coarse{ []
                   {
                     if constexpr (Refine)
                       return dt::Gaussian{ "coarse" };
                     else
                       return std::monostate{};
                   }() };
  dt::Gaussian fine{ "fine" }, artifacts{ "artifacts" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  Manifolds
  estimate (Func source, dt::Gaussian &gaussian,
            const Manifolds *prior = nullptr)
  {
    Var x, y, c;
    const Target device_target = this->get_target ();
    Func samples;
    const Func mean = gaussian.blur (device_target, grid, source, 3);
    dt::Gaussian::store_sum (device_target, mean, 3);

    const Expr g = source (x, y, 0), avg = mean (x, y, 0);
    const Expr value = max (g, 1e-6f);
    const auto ratio = [&] (int i)
      {
        const Expr v = max (source (x, y, i), 1e-6f);
        return prior ? _ev (v) - _ev (value)
                     : log (v / value) / std::log (2.f);
      };
    const Expr first = ratio (1), second = ratio (2);
    const Expr confidence
        = prior ? _confidence (*prior, source, x, y) : Expr (1.f);
    const Expr weight
        = confidence * (2.f / max (2.f, abs (first), abs (second)));
    // ties contribute to both initial estimates, then only to the lower one
    const Expr high = prior ? _ev (g) > _ev (avg) : value >= avg;
    const Expr low = prior ? !high : value <= avg;
    // centering the weighted mean at its floor keeps a clipped guide
    // exactly constant, including when refinement compares tied estimates
    const float floor = prior ? 0.f : 1e-6f;
    samples (x, y, c)
        = mux (c, { max (g - floor, 0.f), first, second,
                    select (high, weight, 0.f), select (low, weight, 0.f) });
    dt::schedule_channels (device_target, samples, x, y, c, 5);

    const auto manifold = [&] (int channel)
      {
        Func weighted, normalized;
        weighted (x, y, c) = select (c == 3, 1.f, samples (x, y, c))
                             * samples (x, y, channel);
        const auto limit
            = [] (Expr v, Expr k) { return select (k == 3, max (v, 0.f), v); };
        const Func sums
            = gaussian.blur (device_target, grid, weighted, 4, limit);
        const Expr mass = max (sums (x, y, 3), .01f);
        const Expr level = floor + sums (x, y, 0) / mass;
        const Expr color
            = select (c == 0, level,
                      level * exp (std::log (2.f) * sums (x, y, c) / mass));
        // fall back to the local average where too few samples contributed
        const Expr mix = (mass - .01f) / .04f;
        normalized (x, y, c)
            = select (mass < .05f, lerp (mean (x, y, c), color, mix), color);
        dt::schedule_channels (device_target, normalized, x, y, c, 3);
        return normalized;
      };
    return { manifold (3), manifold (4) };
  }

  void
  generate ()
  {
    Var x, y, c;
    const Target device_target = this->get_target ();
    // rotate RGB so the guide is channel zero throughout both estimates
    Func source, reduced;
    source (x, y, c) = input (x, y, (guide + c) % 3);
    reduced (x, y, c) = dt::resize_grid (source, input, grid) (x, y, c);
    dt::schedule_channels (device_target, reduced, x, y, c, 3);
    const Manifolds model = [&]
      {
        if constexpr (Refine)
          {
            const auto prior = estimate (reduced, coarse);
            return estimate (reduced, fine, &prior);
          }
        else
          return estimate (reduced, fine);
      }();

    const Func high = dt::resize_grid (model.high, grid, input);
    const Func low = dt::resize_grid (model.low, grid, input);
    const Expr upper = max (high (x, y, 0), 1e-6f),
               lower = max (low (x, y, 0), 1e-6f);
    const Expr value = max (source (x, y, 0), 0.f);
    const Expr span = (log (upper) - log (lower)) / std::log (2.f);
    const Expr distance
        = abs (log (upper) - log (min (max (value, lower), upper)))
          / std::log (2.f);
    const Expr position = distance / max (span, 1e-6f);
    // closer than a quarter stop, the relative position becomes unreliable
    // fallback to the local average can reverse the two levels, but a
    // geometric mean must stay between its two ratios
    const Expr w_low
        = clamp (select (span < .25f, lerp (.5f, position, span / .25f),
                         value <= lower, 1.f, value >= upper, 0.f, position),
                 0.f, 1.f);
    const Expr w_high = 1.f - w_low;

    Func pairs;
    const Expr i = 1 + c / 2;
    const Expr original = max (source (x, y, i), 0.f);
    const Expr a = low (x, y, i) / lower, b = high (x, y, i) / upper;
    // the fallback average can be negative. A fractional power then has no
    // real value and both one-sided modes retain the original color
    const Expr geometric
        = pow (a, w_low) * select (w_high == 0.f, 1.f, pow (b, w_high));
    const Expr invalid = a < 0.f || (w_high != 0.f && b < 0.f);
    const Expr corrected = select (
        w_low == 1.f, value * a, w_low < FLT_EPSILON, value * b, invalid,
        select (mode == 0, 0.f, original), value * geometric);
    const Expr limited
        = select (mode == 1, min (corrected, original), mode == 2,
                  max (corrected, original), corrected);
    pairs (x, y, c) = select (c % 2 == 0, original, max (limited, 0.f));
    dt::schedule_channels (device_target, pairs, x, y, c, 4);

    // a change in either local average attenuates both corrections
    const auto positive = [] (Expr v, Expr) { return max (v, 0.f); };
    const Func mean
        = artifacts.blur (device_target, input, pairs, 4, positive);
    Expr weight = 1.f;
    for (int k : { 0, 2 })
      {
        const Expr difference
            = abs (_ev (mean (x, y, k + 1)) - _ev (mean (x, y, k)));
        weight *= exp (-safety * max (difference, .01f));
      }
    const Expr v = max (input (x, y, c), 0.f);
    const Expr result
        = select (c == (guide + 1) % 3, pairs (x, y, 1), pairs (x, y, 3));
    output (x, y, c) = select (c == 3, input (x, y, 3), c == guide, v,
                               max (1.f - weight, 0.f) * v + weight * result);
    dt::schedule_rgba (device_target, input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (CACorrectRGB<false>, dt_cacorrectrgb)
HALIDE_REGISTER_GENERATOR (CACorrectRGB<true>, dt_cacorrectrgb_refined)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
