/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <Halide.h>

namespace
{
using namespace Halide;

class Vertical : public Generator<Vertical>
{
public:
  Input<Buffer<int32_t, 2>> labels{ "labels" };
  Input<Buffer<double, 2>> positive{ "positive" };
  Output<Buffer<int16_t, 2>> distance{ "distance" };
  Var x, y;
  RDom scan;

  void
  generate ()
  {
    const Expr w = labels.dim (0).extent (), h = labels.dim (1).extent ();
    distance.dim (0).set_bounds (0, w);
    distance.dim (1).set_bounds (0, h);
    // at 6144 per side the no-background sentinel fits in a signed 16-bit
    // value
    distance (x, y) = cast<int16_t> (select (labels (x, y) < 2, 0, w + h));
    scan = RDom (1, h - 1);
    distance (x, scan) = min (distance (x, scan), distance (x, scan - 1) + 1);
    const Expr back = h - 1 - scan;
    distance (x, back) = min (distance (x, back), distance (x, back + 1) + 1);

    // a negative distance excludes the point without changing its squared cost
    RDom disk (-8, 17, -8, 17, 0, positive.dim (1).extent ());
    const Expr px = positive (0, disk.z), py = positive (1, disk.z);
    const Expr u = clamp (cast<int> (px) + disk.x, 0, w - 1);
    const Expr v = clamp (cast<int> (py) + disk.y, 0, h - 1);
    const Expr dx = px - u, dy = py - v;
    disk.where (dx * dx + dy * dy < 64);
    const Expr d = distance (u, v);
    distance (u, v) = min (d, -d);
  }

  void
  schedule ()
  {
    const int lanes = get_target ().natural_vector_size<int16_t> ();
    distance.parallel (y).vectorize (x, lanes, TailStrategy::GuardWithIf);
    for (int i = 0; i < 2; ++i)
      distance.update (i).reorder (x, scan.x).vectorize (
          x, lanes, TailStrategy::GuardWithIf);
    distance.update (2).unscheduled ();
  }
};

class Peak : public Generator<Peak>
{
public:
  Input<Buffer<int16_t, 2>> vertical{ "vertical" };
  Input<int> depth{ "depth" }, position{ "position" };
  Output<Buffer<int32_t, 1>> result{ "result" };
  Var x, y, k;
  Func sites, hull, owner, best, peak;

  void
  generate ()
  {
    const Expr w = vertical.dim (0).extent ();
    const auto square = [] (Expr v) { return v * v; };
    const auto cost = [&] (Expr i)
      { return square (cast<int> (vertical (clamp (i, 0, w - 1), y))); };

    // for any other pixel, the neighbor toward it is closer. unless that
    // neighbor costs more, this site can win only its own column, which
    // the minimum below checks separately
    sites (x, y) = 0;
    RDom pick (1, w - 1);
    pick.where (cost (pick) < max (cost (pick - 1), cost (pick + 1)));
    const Expr count = sites (0, y);
    sites (scatter (clamp (count + 1, 1, w), 0), y) = gather (pick, count + 1);

    // slot zero counts the depth and pushes above the initial site at x=0.
    // each step either pushes the next parabola or pops a dominated one,
    // so the w-1 candidates take at most twice that many steps
    hull (x, y) = Tuple (0, 0);
    RDom step (0, 2 * (w - 1));
    const Expr pushed = hull (0, y)[1], popped = step - pushed;
    step.where (pushed < count);
    const Expr top = clamp (pushed - popped, 0, w - 1);
    const Expr next = sites (clamp (pushed + 1, 1, w), y);
    const Expr site = hull (top + 1, y)[0];
    // integer division floors the crossing. the earlier site wins ties
    const Expr first
        = (square (next) + cost (next) - square (site) - cost (site))
              / (2 * (next - site))
          + 1;
    const Expr push = top == 0 || first > hull (top + 1, y)[1];
    hull (scatter (top + 2, 0), y)
        = Tuple (gather (next, select (push, top + 1, top - 1)),
                 gather (first, pushed + cast<int> (push)));

    // centers increase from left to right, so a prefix maximum fills each span
    owner (x, y) = 0;
    RDom i (0, w);
    i.where (i <= hull (0, y)[0]);
    owner (clamp (hull (i + 1, y)[1], 0, w), y) = hull (i + 1, y)[0];
    RDom sweep (1, w - 1);
    owner (sweep, y) = max (owner (sweep - 1, y), owner (sweep, y));

    RDom col (0, w);
    const Expr center = owner (col, y);
    const Expr d = min (cost (col), cost (center) + square (col - center));
    best (y) = argmax (col, select (vertical (col, y) > 0, d, 0));
    RDom row (vertical.dim (1).min (), vertical.dim (1).extent ());
    peak () = argmax (row, best (row)[1]);
    const Expr line
        = clamp (peak ()[0], vertical.dim (1).min (), vertical.dim (1).max ());
    result (k) = mux (k, { max (depth, peak ()[1]),
                           select (peak ()[1] > depth,
                                   line * w + best (line)[0], position) });
  }

  void
  schedule ()
  {
    best.compute_root ().parallel (y);
    sites.compute_at (best, y);
    hull.compute_at (best, y);
    owner.compute_at (best, y);
    peak.compute_root ();
    result.bound (k, 0, 2).unroll (k);
  }
};
}
HALIDE_REGISTER_GENERATOR (Vertical, dt_ai_vertical)
HALIDE_REGISTER_GENERATOR (Peak, dt_ai_peak)
