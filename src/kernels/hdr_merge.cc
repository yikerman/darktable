/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"

namespace
{
using namespace Halide;

// match the exposure envelope and clipped-neighborhood fallback of
// control/jobs/control_jobs.c:442-459,619-683
class Accumulate : public Generator<Accumulate>
{
public:
  Input<Buffer<float, 3>> mosaic{ "mosaic" }, previous{ "previous" },
      weights{ "weights" };
  Input<float> light{ "light" }, photons{ "photons" }, white{ "white" };
  Input<bool> first{ "first" }, last{ "last" };
  Output<Buffer<float, 3>> result{ "result" }, total{ "total" };
  Var x, y, c;
  void
  generate ()
  {
    const Expr xx = mosaic.dim (0).min () + ((x - mosaic.dim (0).min ()) & ~1);
    const Expr yy = mosaic.dim (1).min () + ((y - mosaic.dim (1).min ()) & ~1);
    const Expr inside
        = xx + 2 <= mosaic.dim (0).max () && yy + 2 <= mosaic.dim (1).max ();
    Func edge = BoundaryConditions::repeat_edge (mosaic);
    RDom r (0, 3, 0, 3);
    const Expr sample = edge (xx + r.x, yy + r.y, 0);
    const Expr offset = 3000.f / 65535.f;
    const Expr hi = max (maximum (sample), 0.f) + offset,
               lo = minimum (sample);
    const Expr a = clamp (hi, 0.f, 1.f), b = 2.f * (1.f - a);
    const Expr envelope
        = select (a < .5f, 1.f - (2.f * a - 1.f) * (2.f * a - 1.f),
                  b * b * (3.f - 2.f * b));
    const Expr w = photons * select (inside, 1.e-8f + envelope, 1.f);
    const Expr prior = select (first, 0.f, weights (x, y, c)),
               value = select (first, 0.f, previous (x, y, c));
    const Expr clipped = inside && hi >= 1.f;
    const Expr replace = prior == 0.f || (prior < 0.f && lo < -prior);
    const Expr raw = mosaic (x, y, c) * light;
    const Expr sum = select (
        clipped,
        select (replace, select (lo + offset >= 1.f, 1.f, raw / white), value),
        select (prior > 0.f, value, 0.f) + w * raw);
    const Expr count
        = select (clipped, select (replace, -lo, prior), max (prior, 0.f) + w);
    result (x, y, c)
        = select (last && count > 0.f, max (0.f, sum / (white * count)), sum);
    total (x, y, c) = count;
  }
  void
  schedule ()
  {
    result.compute_with (total, y).parallel (y).vectorize (
        x, 8, TailStrategy::GuardWithIf);
    total.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

class Proxy : public Generator<Proxy>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> width{ "width" }, height{ "height" };
  Input<float> gamma{ "gamma" };
  Output<Buffer<uint8_t, 2>> output{ "output" };
  Func luma, range, hist, cdf, limits;
  Var x, y, i;
  void
  generate ()
  {
    auto span = [] (Expr p, Expr n, Expr m)
      {
        Expr lo = min (cast<int> (cast<int64_t> (p) * n / m), n - 2);
        Expr hi = min (cast<int> (cast<int64_t> (p + 1) * n / m), n - 1);
        return std::pair{ lo, hi - lo };
      };
    auto [left, dx] = span (x, input.dim (0).extent (), width);
    auto [top, dy] = span (y, input.dim (1).extent (), height);
    RDom taps (0, (input.dim (0).extent () + width - 1) / width, 0,
               (input.dim (1).extent () + height - 1) / height);
    auto at = [&] (int u, int v)
      {
        return input (clamp (left + taps.x + u, 0, input.dim (0).extent () - 1)
                          + input.dim (0).min (),
                      clamp (top + taps.y + v, 0, input.dim (1).extent () - 1)
                          + input.dim (1).min (),
                      0);
      };
    luma (x, y)
        = sum (select (taps.x < dx && taps.y < dy,
                       .25f * (at (0, 0) + at (1, 0) + at (0, 1) + at (1, 1)),
                       0.f))
          / cast<float> (dx * dy);
    RDom p (0, width, 0, height);
    range () = Tuple (Expr (std::numeric_limits<float>::max ()),
                      Expr (std::numeric_limits<float>::lowest ()));
    range () = Tuple (min (range ()[0], luma (p.x, p.y)),
                      max (range ()[1], luma (p.x, p.y)));
    Expr step = (range ()[1] - range ()[0]) / 4096.f;
    hist (i) = 0;
    hist (clamp (
        cast<int> ((luma (p.x, p.y) - range ()[0]) / max (step, 1e-30f)), 0,
        4095)) += 1;
    RDom bin (1, 4095);
    cdf (i) = hist (i);
    cdf (bin) = cdf (bin - 1) + hist (bin);
    RDom b (0, 4096);
    Expr rank = cast<int> (
        round ((width * height - 1) * select (i == 0, .01f, .99f)));
    limits (i)
        = range ()[0]
          + (minimum (select (cdf (b) > rank, Expr (b), 4095)) + .5f) * step;
    Expr t = clamp ((luma (x, y) - limits (0))
                        / (limits (1) - limits (0) + 1.e-6f),
                    0.f, 1.f);
    output (x, y) = saturating_cast<uint8_t> (
        pow (floor (t * 4095.f + .5f) / 4095.f, 1.f / gamma) * 255.f);
  }
  void
  schedule ()
  {
    luma.compute_root ().parallel (y);
    range.compute_root ();
    hist.compute_root ();
    cdf.compute_root ();
    limits.compute_root ();
    output.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

class Warp : public Generator<Warp>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<float[9]> h{ "h" };
  Output<Buffer<float, 3>> output{ "output" };
  Var x, y, c;
  void
  generate ()
  {
    const Expr left = input.dim (0).min (), top = input.dim (1).min ();
    auto row = [&] (int i)
      { return h[i] * (x - left) + h[i + 1] * (y - top) + h[i + 2]; };
    const Expr sx = clamp (row (0) / row (6) + left, cast<float> (left),
                           cast<float> (input.dim (0).max ()));
    const Expr sy = clamp (row (3) / row (6) + top, cast<float> (top),
                           cast<float> (input.dim (1).max ()));
    RDom taps (-1, 4, -1, 4);
    const Expr i = cast<int> (floor (sx)) + taps.x,
               j = cast<int> (floor (sy)) + taps.y;
    const Expr u = clamp (i, left, input.dim (0).max ()),
               v = clamp (j, top, input.dim (1).max ());
    const Expr valid
        = i == u && j == v && sensor.color (u, v) == sensor.color (x, y);
    const Expr weight
        = select (valid, (2.f - abs (i - sx)) * (2.f - abs (j - sy)), 0.f);
    Func sums;
    sums (x, y) = Tuple (0.f, 0.f);
    sums (x, y) = Tuple (sums (x, y)[0] + weight * input (u, v, 0),
                         sums (x, y)[1] + weight);
    // at extreme X-Trans edges the tent can miss a color entirely
    const Expr bx = clamp (cast<int> (round (sx)), left, input.dim (0).max ());
    const Expr by = clamp (cast<int> (round (sy)), top, input.dim (1).max ());
    RDom ring (-6, 13, -6, 13);
    const Expr fx = clamp (bx + ring.x, left, input.dim (0).max ()),
               fy = clamp (by + ring.y, top, input.dim (1).max ());
    auto closest
        = argmin (select (sensor.color (fx, fy) == sensor.color (x, y),
                          ring.x * ring.x + ring.y * ring.y, 1000));
    Expr fallback
        = input (clamp (bx + closest[0], left, input.dim (0).max ()),
                 clamp (by + closest[1], top, input.dim (1).max ()), 0);
    output (x, y, c) = select (sums (x, y)[1] > 0.f,
                               sums (x, y)[0] / sums (x, y)[1], fallback);
  }
  void
  schedule ()
  {
    output.parallel (y);
  }
};
}
HALIDE_REGISTER_GENERATOR (Accumulate, dt_hdr_accumulate)
HALIDE_REGISTER_GENERATOR (Proxy, dt_hdr_proxy)
HALIDE_REGISTER_GENERATOR (Warp, dt_hdr_warp)
