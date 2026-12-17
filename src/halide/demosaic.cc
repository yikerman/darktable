/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    Ratio corrected demosaicing 2.3 by Luis Sanz Rodríguez
    https://github.com/LuisSR/RCD-Demosaicing
    Optimizations by Luis Sanz Rodríguez, Ingo Weyrich and Hanno Schwalm.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

constexpr float eps = 1e-5f;

struct Estimate
{
  Expr value, gradient;
};

static Expr _weighted(const Estimate &a, const Estimate &b)
{
  return (a.value * b.gradient + b.value * a.gradient) / (a.gradient + b.gradient);
}

static Expr _direction(Expr a, Expr b)
{
  const Expr first = max(1e-10f, a), second = max(1e-10f, b);
  return first / (first + second);
}

static Expr _refine(Func direction, Expr x, Expr y)
{
  const Expr center = direction(x, y);
  const Expr neighbor = .25f * (direction(x - 1, y - 1) + direction(x + 1, y - 1)
                                + direction(x - 1, y + 1) + direction(x + 1, y + 1));
  return select(abs(.5f - center) < abs(.5f - neighbor), neighbor, center);
}

static Expr _high_pass(Func src, Expr x, Expr y, int dx, int dy)
{
  const auto sample = [&](int i) { return src(x + i * dx, y + i * dy); };
  const Expr diff = sample(-3) - sample(-1) - sample(1) + sample(3)
                    - 3.f * (sample(-2) + sample(2)) + 6.f * sample(0);
  return diff * diff;
}

class DemosaicRcd : public Generator<DemosaicRcd>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<uint32_t> filters{ "filters" };
  Input<float> scale{ "scale" };
  Input<int> origin_x{ "origin_x" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    Func raw, cfa, edge, color;
    const Func source = BoundaryConditions::repeat_edge(input);
    raw(x, y) = source(x, y, 0);
    cfa(x, y) = max(0.f, raw(x, y)) / scale;
    color(x, y) = dt::bayer_color(x, y, filters);
    edge(x, y) = min(min(x - input.dim(0).min(), input.dim(0).max() - x),
                     min(y - input.dim(1).min(), input.dim(1).max() - y));
    const Expr is_green = (color(x, y) & 1) != 0;
    const Expr red_row = color(x + 1, y) == 0;

    Func vh, pq, low, green, opposite;
    const auto energy = [&](int dx, int dy) {
      return _high_pass(cfa, x - dx, y - dy, dx, dy) + _high_pass(cfa, x, y, dx, dy)
           + _high_pass(cfa, x + dx, y + dy, dx, dy);
    };
    vh(x, y) = select(edge(x, y) >= 4, _direction(energy(0, 1), energy(1, 0)), 0.f);
    const Expr horizontal = _refine(vh, x, y);

    low(x, y) = cfa(x, y)
              + .5f * (cfa(x, y - 1) + cfa(x, y + 1) + cfa(x - 1, y) + cfa(x + 1, y))
              + .25f * (cfa(x - 1, y - 1) + cfa(x + 1, y - 1)
                        + cfa(x - 1, y + 1) + cfa(x + 1, y + 1));
    const auto gradient = [&](int dx, int dy) {
      const auto sample = [&](int i) { return cfa(x + i * dx, y + i * dy); };
      return eps + abs(sample(1) - sample(-1)) + abs(sample(0) - sample(2))
                 + abs(sample(1) - sample(3)) + abs(sample(2) - sample(4));
    };
    const Expr n = gradient(0, -1), s = gradient(0, 1), w = gradient(-1, 0), e = gradient(1, 0);
    // correct the ratio in flat areas without increasing overshoot across edges
    const Expr t = clamp((max(max(n, s), max(w, e)) - (eps + 1e-4f)) / 9e-4f, 0.f, 1.f);
    const Expr bias = eps * (1.f - t * t * (3.f - 2.f * t));
    const auto cardinal = [&](int dx, int dy, Expr grad) {
      const Expr ratio = (2.f * low(x, y) + bias) / (eps + low(x, y) + low(x + 2 * dx, y + 2 * dy));
      return Estimate{ cfa(x + dx, y + dy) * ratio, grad };
    };
    const Expr vertical = _weighted(cardinal(0, -1, n), cardinal(0, 1, s));
    const Expr across = _weighted(cardinal(-1, 0, w), cardinal(1, 0, e));
    green(x, y) = select(is_green, cfa(x, y), lerp(vertical, across, horizontal));

    // diagonal estimates pair columns from the full reconstruction origin
    const auto diagonal_energy = [&](int dx) {
      const auto high = [&](int i) {
        return _high_pass(cfa, origin_x + 2 * ((x + i * dx - origin_x) / 2) + 1, y + i, dx, 1);
      };
      return high(-1) + high(0) + high(1);
    };
    pq(x, y) = _direction(diagonal_energy(1), diagonal_energy(-1));

    // the same difference interpolation estimates R at B and B at R, then both at G
    const auto difference = [&](Func channel, int dx, int dy) {
      const Expr here = channel(x + dx, y + dy);
      const Expr grad = eps + abs(here - channel(x - dx, y - dy))
                      + abs(here - channel(x + 3 * dx, y + 3 * dy))
                      + abs(green(x, y) - green(x + 2 * dx, y + 2 * dy));
      return Estimate{ here - green(x + dx, y + dy), grad };
    };
    const auto pair = [&](Func channel, int dx, int dy) {
      return _weighted(difference(channel, -dx, -dy), difference(channel, dx, dy));
    };
    opposite(x, y) = green(x, y) + lerp(pair(cfa, 1, 1), pair(cfa, -1, 1), _refine(pq, x, y));
    const auto red_blue = [&](int channel) {
      Func known;
      known(x, y) = select(color(x, y) == channel, cfa(x, y), opposite(x, y));
      const Expr estimated = green(x, y) + lerp(pair(known, 0, 1), pair(known, 1, 0), horizontal);
      return select(is_green, estimated, known(x, y));
    };
    const Expr rcd = scale * max(0.f, mux(c, { red_blue(0), green(x, y), red_blue(2), 0.f }));

    // PPG supplies the nine-pixel margin where RCD lacks support
    const auto border = [&](int channel) {
      Expr sum = 0.f, count = 0.f;
      for(int j = -1; j <= 1; j++)
        for(int i = -1; i <= 1; i++)
        {
          const Expr present = edge(x + i, y + j) >= 0 && color(x + i, y + j) == channel;
          sum += select(present, raw(x + i, y + j), 0.f);
          count += select(present, 1.f, 0.f);
        }
      return select(color(x, y) == channel || count == 0.f, raw(x, y), sum / max(1.f, count));
    };
    const auto guess = [&](int dx, int dy) {
      const auto sample = [&](int i) { return raw(x + i * dx, y + i * dy); };
      const Expr a = sample(-1), b = sample(1), p = sample(0);
      const Expr value = .25f * (2.f * (a + p + b) - sample(2) - sample(-2));
      const Expr grad = 3.f * (abs(sample(-2) - p) + abs(sample(2) - p) + abs(a - b))
                      + 2.f * (abs(sample(3) - b) + abs(sample(-3) - a));
      return Estimate{ clamp(value, min(a, b), max(a, b)), grad };
    };
    Func ppg_green;
    const Estimate gx = guess(1, 0), gy = guess(0, 1);
    ppg_green(x, y) = max(0.f, select(edge(x, y) < 3, border(1), is_green, raw(x, y),
                                      gx.gradient > gy.gradient, gy.value, gx.value));
    const auto interpolate = [&](int dx, int dy) {
      const Expr a = max(0.f, raw(x - dx, y - dy)), b = max(0.f, raw(x + dx, y + dy));
      const Expr u = ppg_green(x - dx, y - dy), v = ppg_green(x + dx, y + dy);
      const Expr g = ppg_green(x, y);
      return Estimate{ .5f * (a + b + 2.f * g - u - v), abs(a - b) + abs(u - g) + abs(v - g) };
    };
    const Estimate p = interpolate(1, 1), q = interpolate(-1, 1);
    const Expr cross = select(p.gradient > q.gradient, q.value, p.gradient < q.gradient, p.value,
                              .5f * (p.value + q.value));
    const auto ppg_color = [&](int channel) {
      const Expr same_row = channel == 0 ? red_row : !red_row;
      const Expr at_green = select(same_row, interpolate(1, 0).value, interpolate(0, 1).value);
      return select(edge(x, y) == 0, border(channel), is_green, at_green,
                    color(x, y) == channel, raw(x, y), cross);
    };
    const Expr ppg = max(0.f, mux(c, { ppg_color(0), ppg_green(x, y), ppg_color(2), 0.f }));
    const Expr interior = edge(x, y) >= 9 && input.dim(0).extent() >= 20 && input.dim(1).extent() >= 20;
    output(x, y, c) = select(likely(interior), rcd, ppg);

    input.dim(2).set_bounds(0, 1).set_stride(1);
    dt::interleaved_rgba(output);
    output.bound(c, 0, 4).reorder(c, x, y).unroll(c);
    Var xi, yi;
    if(get_target().has_gpu_feature())
    {
      for(Func f : { cfa, vh, pq, green, opposite, ppg_green })
        f.compute_root().gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
    else
    {
      const int lanes = get_target().natural_vector_size<float>();
      output.tile(x, y, xi, yi, 128, 64, TailStrategy::GuardWithIf)
            .vectorize(xi, lanes, TailStrategy::GuardWithIf).parallel(y);
      for(Func f : { cfa, vh, pq, low, green, opposite, ppg_green })
        f.compute_at(output, x).vectorize(x, lanes, TailStrategy::GuardWithIf);
    }
  }
};
}

HALIDE_REGISTER_GENERATOR(DemosaicRcd, dt_demosaic_rcd)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
