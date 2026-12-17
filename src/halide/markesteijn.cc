/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    Frank Markesteijn's algorithm for Fuji X-Trans sensors, adapted from dcraw 9.20.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "color.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

struct Estimate
{
  Expr red, blue, cost;
};

static Expr _square(Expr a)
{
  return a * a;
}

static Estimate _solitary(Func raw, Func green, Expr x, Expr y, Expr d, Expr near_red, int dx, int dy)
{
  Expr value[2], cost = 0.f;
  for(int i = 0; i < 2; i++)
  {
    const int u = (i+1) * dx, v = (i+1) * dy;
    const Expr a = green(x+u, y+v, d), b = green(x-u, y-v, d);
    const Expr p = raw(x+u, y+v), q = raw(x-u, y-v);
    const Expr diff = 2.f * raw(x, y) - a - b;
    value[i] = .5f * (diff + p + q);
    cost += _square(a - b - p + q) + _square(diff);
  }
  return { select(near_red, value[0], value[1]), select(near_red, value[1], value[0]), cost };
}

static dt::RGB _ypbpr(Func rgb, Expr x, Expr y, Expr d)
{
  const Expr red = rgb(x, y, d)[0], green = rgb(x, y, d)[1], blue = rgb(x, y, d)[2];
  const Expr luma = .2627f * red + .6780f * green + .0593f * blue;
  return { luma, (blue - luma) * .56433f, (red - luma) * .67815f };
}

template<bool refine>
class Markesteijn : public Generator<Markesteijn<refine>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  GeneratorInput<int> sgx{ "sgx" }, sgy{ "sgy" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, d, c;
    Func raw, color, edge, limits;
    const Func src = BoundaryConditions::repeat_edge(input);
    raw(x, y) = max(0.f, src(x, y, 0));
    color(x, y) = sensor.color(x, y);
    edge(x, y) = min(x - input.dim(0).min(), input.dim(0).max() - x,
                     y - input.dim(1).min(), input.dim(1).max() - y);

    // each 3x3 cell has a solitary green center, red or blue sides and green corners
    const Expr px = (x - sgx + 1) % 3 - 1, py = (y - sgy + 1) % 3 - 1;
    const Expr side = color(x, y) != 1;
    const Expr corner = px != 0 && py != 0;
    const Expr red = color(x, y) == 0;
    const Expr center = raw(x, y);
    const auto along = [&](int i) { return raw(x+i*px, y+i*py); };
    const auto across = [&](int i) { return raw(x+i*py, y-i*px); };
    const Expr diag1 = raw(x+px+py, y+py-px), diag2 = raw(x+px-py, y+py+px);
    const Expr lo = min(across(1), across(-1), along(2), along(-1), diag1, diag2);
    const Expr hi = max(across(1), across(-1), along(2), along(-1), diag1, diag2);
    limits(x, y) = Tuple(lo, hi);

    // a pair shares six green samples. The four planes follow x, y and the two diagonals
    const Expr transverse = d == select(py == 0, 1, 0);
    const Expr qx = select(d < 2, -px, d == 2, px+py, px-py);
    const Expr qy = select(d < 2, -py, d == 2, py+px, py-px);
    const auto diagonal = [&](int i) { return raw(x+i*qx, y+i*qy); };
    const Expr perpendicular = .6796875f * (across(1) + across(-1))
                             - .1796875f * (across(2) + across(-2));
    const Expr axial = .87109375f * along(-1) + .13f * along(2) + .359375f * (center - along(-2));
    const Expr oblique = .640625f * diagonal(1) + .359375f * diagonal(-2)
                       + .12890625f * (2.f * center - diagonal(3) - diagonal(-3));
    const Expr estimate = select(transverse, perpendicular, d < 2, axial, oblique);
    std::vector<Func> directional;
    Func first, last;
    for(int pass = 0; pass < (refine ? 3 : 1); pass++)
    {
      Func green, isolated, paired, rgb;
      Expr value = estimate;
      if(pass)
      {
        const auto sample = [&](int i) {
          const auto v = last(x+i*qx, y+i*qy, d);
          return select(red, v[0], v[2]);
        };
        const Expr corrected = diagonal(-2) + 2.f * diagonal(1) - sample(-2) - 2.f * sample(1)
                             + 3.f * center;
        value = select(transverse, perpendicular, corrected * (1.f / 3.f));
      }
      // rounding before a comparison can change which directions contribute
      green(x, y, d) = select(side, clamp(strict_float(value), limits(x, y)[0], limits(x, y)[1]), center);

      const Expr near_red = color(x+1, y) == 0;
      const auto h = _solitary(raw, green, x, y, d, near_red, 1, 0);
      const auto v = _solitary(raw, green, x, y, d, !near_red, 0, 1);
      const Expr horizontal = d == 0 || (d > 1 && h.cost < v.cost);
      isolated(x, y, d) = strict_float(Tuple(select(horizontal, h.red, v.red), select(horizontal, h.blue, v.blue)));

      const Expr g = green(x, y, d);
      const Expr ax = select(py == 0, 1, 0), ay = 1-ax;
      const Expr a = green(x+ax, y+ay, d), b = green(x-ax, y-ay, d);
      const Expr u = green(x+3*ay, y+3*ax, d), w = green(x-3*ay, y-3*ax, d);
      const Expr near = select(red, isolated(x-px, y-py, d)[1], isolated(x-px, y-py, d)[0]);
      const Expr use_pair = !transverse || abs(g-a) + abs(g-b) < 2.f * (abs(g-u) + abs(g-w));
      const Expr opposite = .5f * strict_float(select(use_pair, along(1) + near + 2.f*g - a - b,
                                        across(3) + across(-3) + 2.f*g - u - w));
      paired(x, y, d) = Tuple(select(!side, isolated(x, y, d)[0], red, center, opposite),
                              select(!side, isolated(x, y, d)[1], red, opposite, center));

      // the one-pass method fills only the two cardinal planes at 2x2 greens
      const Expr dx = select(d == 1, 0, d == 3, py, -px);
      const Expr dy = select(d == 0, 0, d == 2, -px, -py);
      const Expr asymmetric = d < 2 || (px == py) == (d == 2);
      const Expr step = select(asymmetric, -2, -1);
      const Expr gx = green(x+dx, y+dy, d), gy = green(x+step*dx, y+step*dy, d);
      const auto complete = [&](int channel) {
        const Expr p = paired(x+dx, y+dy, d)[channel], q = paired(x+step*dx, y+step*dy, d)[channel];
        const Expr interp = select(asymmetric, (3.f*g - 2.f*gx - gy + 2.f*p + q) * (1.f / 3.f),
                                   .5f * (2.f*g - gx - gy + p + q));
        return select(corner, select(refine || d < 2, interp, 0.f), paired(x, y, d)[channel]);
      };
      rgb(x, y, d) = strict_float(Tuple(complete(0), g, complete(1)));
      directional.insert(directional.end(), { green, isolated, paired, rgb });
      if(!pass) first = rgb;
      last = rgb;
    }

    constexpr int ndir = refine ? 8 : 4;
    Func derivative, threshold, homogeneous, vertical, score;
    const Expr dir = d % 4;
    const Expr dx = select(dir == 1, 0, dir == 3, -1, 1);
    const Expr dy = select(dir == 0, 0, 1);
    const auto curvature = [&](Func rgb) {
      const dt::RGB a = _ypbpr(rgb, x+dx, y+dy, dir);
      const dt::RGB b = _ypbpr(rgb, x-dx, y-dy, dir);
      const dt::RGB p = _ypbpr(rgb, x, y, dir);
      Expr cost = 0.f;
      for(int i = 0; i < 3; i++)
        cost += _square(2.f*p[i] - a[i] - b[i]);
      return cost;
    };
    derivative(x, y, d) = strict_float(select(d < 4, curvature(first), curvature(last)));
    Expr smallest = derivative(x, y, 0);
    for(int i = 1; i < ndir; i++)
      smallest = min(smallest, derivative(x, y, i));
    threshold(x, y) = max(8.f * smallest, 1e-10f);
    Expr count = 0;
    for(int j = -1; j <= 1; j++)
      for(int i = -1; i <= 1; i++)
        count += cast<int>(derivative(x+i, y+j, d) <= threshold(x, y));
    homogeneous(x, y, d) = count;
    Expr column = 0, row = 0;
    for(int i = -2; i <= 2; i++)
      column += homogeneous(x, y+i, d);
    vertical(x, y, d) = column;
    for(int i = -2; i <= 2; i++)
      row += vertical(x+i, y, d);
    score(x, y, d) = row;
    directional.insert(directional.end(), { derivative, homogeneous, vertical, score });

    Expr best = score(x, y, 0);
    for(int i = 1; i < ndir; i++)
      best = max(best, score(x, y, i));
    const Expr minimum = best - (best >> 3);
    dt::RGB total = { 0.f, 0.f, 0.f };
    Expr weight = 0.f;
    for(int i = 0; i < ndir; i++)
    {
      Expr keep = score(x, y, i) >= minimum;
      if(refine) keep = keep && score(x, y, i) >= score(x, y, i ^ 4);
      const auto sample = (i < 4 ? first : last)(x, y, i % 4);
      for(int k = 0; k < 3; k++) total[k] += select(keep, sample[k], 0.f);
      weight += select(keep, 1.f, 0.f);
    }
    const Expr result = mux(c, { total[0], total[1], total[2] }) / weight;

    // VNG linear interpolation supplies the margin. At the outer edge all neighbors weigh equally
    Expr sum = 0.f, norm = 0.f;
    for(int j = -1; j <= 1; j++)
      for(int i = -1; i <= 1; i++)
      {
        const Expr present = edge(x+i, y+j) >= 0 && color(x+i, y+j) == c;
        const Expr w = select(!present, 0.f, edge(x, y) == 0 || (i && j), 1.f, 2.f);
        sum += w * raw(x+i, y+j);
        norm += w;
      }
    const Expr border = select(color(x, y) == c || norm == 0.f, center, sum / max(1.f, norm));
    const Expr interior = edge(x, y) >= (refine ? 17 : 12);
    output(x, y, c) = select(c == 3, 0.f, likely(interior), max(0.f, result), border);

    input.dim(2).set_bounds(0, 1).set_stride(1);
    dt::interleaved_rgba(output);
    output.bound(c, 0, 4).reorder(c, x, y).unroll(c);
    Var xi, yi;
    const Target device_target = this->get_target();
    if(device_target.has_gpu_feature())
    {
      // keep the direction planes bounded even for full sensor exports
      Var band, di;
      output.split(y, band, y, 256, TailStrategy::GuardWithIf)
            .gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      for(Func f : { raw, color, limits, threshold })
        f.compute_at(output, band).gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      for(Func f : directional)
        f.compute_at(output, band).gpu_tile(x, y, d, xi, yi, di, 16, 16, 1, TailStrategy::GuardWithIf);
    }
    else
    {
      const int lanes = device_target.natural_vector_size<float>();
      output.tile(x, y, xi, yi, 128, 64, TailStrategy::GuardWithIf)
            .vectorize(xi, lanes, TailStrategy::GuardWithIf).parallel(y);
      directional.insert(directional.end(), { raw, color, limits, threshold });
      for(Func f : directional)
        f.compute_at(output, x).vectorize(x, lanes, TailStrategy::GuardWithIf);
    }
  }
};
}

HALIDE_REGISTER_GENERATOR(Markesteijn<false>, dt_demosaic_markesteijn)
HALIDE_REGISTER_GENERATOR(Markesteijn<true>, dt_demosaic_markesteijn3)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
