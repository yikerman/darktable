/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "box.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Luma : public Generator<Luma>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> codes{ "codes" };
  Output<Buffer<float, 3>> output{ "output" };
  void
  generate ()
  {
    Var x, y, c;
    Expr sum = 0.f;
    for (int k = 0; k < 3; ++k)
      {
        const Expr sample = max (input (x, y, k), 0.f);
        sum += select (codes != 0, pow (sample, 4.4f), sample * sample);
      }
    output (x, y, c) = sqrt (sum);
    dt::interleaved_rgba (input);
    output.dim (2).set_bounds (0, 1).set_stride (1);
    dt::schedule_channels (get_target (), output, x, y, c, 1);
  }
};

class Detail : public Generator<Detail>
{
public:
  Input<Buffer<float, 3>> luma{ "luma" };
  Output<Buffer<float, 3>> detail{ "detail" };
  Output<Buffer<float, 1>> thresholds{ "thresholds" };
  void
  generate ()
  {
    Var x, y, c;
    const auto bounded = BoundaryConditions::repeat_edge (luma);
    const auto gradient = [&] (int d)
      {
        const auto length
            = [] (Expr a, Expr b) { return sqrt (a * a + b * b); };
        return .5f
               * (length (bounded (x + d, y, 0) - bounded (x - d, y, 0),
                          bounded (x, y + d, 0) - bounded (x, y - d, 0))
                  + length (
                      bounded (x + d, y + d, 0) - bounded (x - d, y - d, 0),
                      bounded (x - d, y + d, 0) - bounded (x + d, y - d, 0)));
      };
    const Expr x0 = luma.dim (0).min () + 2, y0 = luma.dim (1).min () + 2;
    const Expr w = luma.dim (0).extent () - 4, h = luma.dim (1).extent () - 4;
    Func response;
    response (x, y, c)
        = select (x >= x0 && x < x0 + w && y >= y0 && y < y0 + h,
                  gradient (1) - .67f * (gradient (2) - 1.f / 256.f), 0.f);
    dt::schedule_channels (get_target (), response, x, y, c, 1);
    const Func mean = dt::box_mean (get_target (), luma, response, 2, 1, 1);
    detail (x, y, c) = mean (x, y, c);

    // focus_peaking.h:146 uses the mean absolute deviation
    RDom r (x0, w, y0, h);
    const Expr n = cast<float> (w) * h;
    Func average, deviation;
    average () = sum (mean (r.x, r.y, 0)) / n;
    deviation () = sum (abs (mean (r.x, r.y, 0) - average ())) / n;
    thresholds (c) = average () + deviation () * mux (c, { 2.5f, 5.f, 10.f });
    thresholds.dim (0).set_bounds (0, 3);
    detail.dim (2).set_bounds (0, 1).set_stride (1);
    dt::schedule_channels (get_target (), detail, x, y, c, 1);
    average.compute_root ();
    deviation.compute_root ();
  }
};

class Peak : public Generator<Peak>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, detail{ "detail" };
  Input<Buffer<float, 1>> thresholds{ "thresholds" };
  Output<Buffer<float, 3>> output{ "output" };
  void
  generate ()
  {
    Var x, y, c;
    const Expr d = detail (x, y, 0);
    output (x, y, c) = select (c == 3, input (x, y, c), d > thresholds (2),
                               select (c == 2, 0.f, 1.f), d > thresholds (1),
                               select (c == 1, 1.f, 0.f), d > thresholds (0),
                               select (c == 2, 1.f, 0.f), input (x, y, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

// CDF 2/2 lifting on the green channel. Each pass keeps the coarse
// samples in place for the next, as in common/focus.h:42-85
class Clusters : public Generator<Clusters>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> codes{ "codes" };
  Output<Buffer<float, 3>> clusters{ "clusters" };
  void
  generate ()
  {
    Var x, y, c, k;
    const Expr w = input.dim (0).extent (), h = input.dim (1).extent ();
    const Expr g
        = clamp (input (x + input.dim (0).min (), y + input.dim (1).min (), 1),
                 0.f, 1.f);
    Func plane;
    plane (x, y) = cast<int> (
        .5f + 255.f * select (codes != 0, g, pow (g, 1.f / 2.2f)));
    dt::interleaved_rgba (input);
    const auto lift = [&] (Func src, int s, bool vertical)
      {
        const Expr n = vertical ? h : w, i = vertical ? Expr (y) : Expr (x);
        const auto at = [&] (Func f, Expr a)
          {
            a = clamp (a, 0, n - 1);
            return vertical ? f (x, a) : f (a, y);
          };
        Func predict, update;
        const Expr left = at (src, i - s);
        const Expr right = select (i + s < n, at (src, i + s), left);
        predict (x, y) = clamp (src (x, y) - (left + right) / 2, -127, 128);
        const Expr a = at (predict, i - s), b = at (predict, i + s);
        const Expr adjust = select (i < s, b * 2, i + s >= n, a * 2, a + b);
        update (x, y)
            = select (i % (2 * s) == 0,
                      (src (x, y) + div_round_to_zero (adjust, 4)) & 255,
                      i % (2 * s) == s, predict (x, y) + 127, src (x, y));
        update.compute_root ().parallel (y);
        return update;
      };
    for (int s : { 2, 4 })
      {
        plane = lift (lift (plane, s, false), s, true);
        RDom r (0, (w + s * 2 - 1) / (s * 2), 0, (h + s * 2 - 1) / (s * 2), 0,
                2);
        const Expr i = r.x * s * 2, j = r.y * s * 2, u = i + r.z * s,
                   v = j + (1 - r.z) * s;
        const Expr diff
            = cast<float> (abs (plane (min (u, w - 1), min (v, h - 1)) - 127))
              * (s == 2 ? 1.f : 1.5f);
        const Expr index = clamp (i * 5 / w + 5 * (j * 5 / h), 0, 24);
        Func sums;
        sums (k, c) = 0.f;
        const Expr a = cast<float> (i), b = cast<float> (j);
        sums (index, c) += select (
            u < w && v < h && diff >= 11.f,
            mux (c, { 1.f, a, b, a * a, b * b, floor (diff) }), 0.f);
        sums.compute_root ().bound (c, 0, 6).unroll (c);
        sums.update ().unroll (c);
        if (s == 2)
          clusters (k, c, x) = 0.f;
        clusters (k, c, s / 2 - 1) = sums (k, c);
      }
    clusters.dim (0).set_bounds (0, 25);
    clusters.dim (1).set_bounds (0, 6);
    clusters.dim (2).set_bounds (0, 2);
  }
};
}
HALIDE_REGISTER_GENERATOR (Luma, dt_focus_luma)
HALIDE_REGISTER_GENERATOR (Detail, dt_focus_detail)
HALIDE_REGISTER_GENERATOR (Peak, dt_focus_peak)
HALIDE_REGISTER_GENERATOR (Clusters, dt_focus_clusters)
