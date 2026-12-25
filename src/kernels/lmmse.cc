/*
    This file is part of darktable,
    Copyright (C) 2021-2026 darktable developers.

    Directional LMMSE demosaicing by L. Zhang and X. Wu, IEEE TIP 14,
    pp. 2167-2178, 2005. EECI refinement by L. Chang and Y. P. Tan.
    Adapted from librtprocess and RawTherapee by Paul Lee, Jacques Desmis,
    Ingo Weyrich and Hanno Schwalm.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "median.h"
#include "pointwise.h"
#include "ppg.h"

#include <array>
#include <cmath>

namespace
{
using namespace Halide;

static Expr
_encode (Expr value)
{
  const Expr v = clamp (value, 0.f, 1.f);
  return select (v <= .001867f, 17.f * v,
                 1.044445f * pow (v, 1.f / 2.4f) - .044445f);
}

static Expr
_decode (Expr value)
{
  const Expr v = clamp (value, 0.f, 1.f);
  return select (v <= .031746f, v / 17.f,
                 pow ((v + .044445f) / 1.044445f, 2.4f));
}

struct Estimate
{
  Expr value, variance;
};

static Estimate
_estimate (Func diff, Func low, Expr x, Expr y, int d)
{
  const int dx = 1 - d, dy = d;
  const auto sample
      = [&] (Func f, int i) { return f (x + i * dx, y + i * dy)[d]; };
  Expr mean = 0.f;
  for (int i = -4; i <= 4; i++)
    mean += sample (low, i);
  mean /= 9.f;
  Expr signal = 1e-7f, noise = 1e-7f;
  for (int i = -4; i <= 4; i++)
    {
      const Expr value = sample (low, i);
      const Expr delta = value - mean;
      const Expr residual = value - sample (diff, i);
      signal += delta * delta;
      noise += residual * residual;
    }
  return { (sample (diff, 0) * signal + sample (low, 0) * noise)
               / (signal + noise),
           signal * noise / (signal + noise) };
}

template <typename Sample>
static Expr
_weighted (Func cfa, Func guide, Expr x, Expr y, Sample sample)
{
  Expr sum = 0.f, weight = 0.f;
  const auto add = [&] (int dx, int dy)
    {
      const Expr cfa_gradient
          = abs (cfa (x + 2 * dx, y + 2 * dy) - cfa (x, y));
      const Expr guide_gradient
          = abs (guide (x + dx, y + dy) - guide (x - dx, y - dy));
      const Expr w = 1.f / (1.f + cfa_gradient + guide_gradient);
      sum += w * sample (x + dx, y + dy);
      weight += w;
    };
  add (-1, 0);
  add (1, 0);
  add (0, -1);
  add (0, 1);
  return sum / weight;
}

class DemosaicLmmse : public Generator<DemosaicLmmse>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<uint32_t> filters{ "filters" };
  Input<float> scale{ "scale" };
  Input<int> mode{ "mode" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func raw, cfa, color, edge;
    const Func source = BoundaryConditions::constant_exterior (input, 0.f);
    raw (x, y) = source (x, y, 0);
    cfa (x, y) = _encode (raw (x, y) / scale);
    color (x, y) = dt::bayer_color (x, y, filters);
    edge (x, y)
        = min (min (x - input.dim (0).min (), input.dim (0).max () - x),
               min (y - input.dim (1).min (), input.dim (1).max () - y));
    const Expr is_green = (color (x, y) & 1) != 0;
    const Expr is_red = color (x, y) == 0;
    const Expr red_row = color (x + 1, y) == 0;

    Func diff, low, estimate;
    const Expr center = cfa (x, y);
    const Expr diagonal = .0625f
                              * (cfa (x - 1, y - 1) + cfa (x + 1, y - 1)
                                 + cfa (x - 1, y + 1) + cfa (x + 1, y + 1))
                          + .25f * center;
    const auto difference = [&] (int dx, int dy)
      {
        const auto sample
            = [&] (int i) { return cfa (x + i * dx, y + i * dy); };
        const Expr value = -.25f * (sample (-2) + sample (2))
                           + .5f * (sample (-1) + center + sample (1));
        const Expr clipped = clamp (value, 0.f, 1.f);
        const Expr highlight = center > 1.75f * (diagonal + .5f * value);
        const Expr green = select (
            highlight, dt::median3 (value, sample (-1), sample (1)), clipped);
        return select (edge (x, y) < -2, 0.f, is_green, center - clipped,
                       green - center);
      };
    diff (x, y) = Tuple (difference (1, 0), difference (0, 1));

    const auto lowpass = [&] (int d)
      {
        const int dx = 1 - d, dy = d;
        const auto sample
            = [&] (int i) { return diff (x + i * dx, y + i * dy)[d]; };
        Expr sum = sample (0);
        float weight = 1.f;
        for (int i = 1; i <= 4; i++)
          {
            const float w = std::exp (-i * i / 8.f);
            sum += w * (sample (-i) + sample (i));
            weight += 2.f * w;
          }
        return select (edge (x, y) >= 0, sum / weight, 0.f);
      };
    low (x, y) = Tuple (lowpass (0), lowpass (1));
    const Estimate h = _estimate (diff, low, x, y, 0),
                   v = _estimate (diff, low, x, y, 1);
    const Expr delta = (h.value * v.variance + v.value * h.variance)
                       / (h.variance + v.variance);
    estimate (x, y) = select (edge (x, y) >= 0, -delta, 0.f);

    // the measured channel and the two differences R-G and B-G determine all
    // three channels
    const Expr horizontal = .5f * (estimate (x - 1, y) + estimate (x + 1, y));
    const Expr vertical = .5f * (estimate (x, y - 1) + estimate (x, y + 1));
    const Expr opposite
        = .25f
          * (estimate (x - 1, y - 1) + estimate (x + 1, y - 1)
             + estimate (x - 1, y + 1) + estimate (x + 1, y + 1));
    Func basic;
    basic (x, y)
        = Tuple (select (is_green, select (red_row, horizontal, vertical),
                         is_red, estimate (x, y), opposite),
                 select (is_green, select (red_row, vertical, horizontal),
                         is_red, opposite, estimate (x, y)));
    std::vector<Func> stages{ cfa, diff, low, estimate, basic };
    // the original median passes leave the last three rows and the first two
    // unchanged
    const Expr correct = edge (x, y) >= 2 && y < input.dim (1).max () - 2;
    const auto median = [&] (Func src)
      {
        const Expr r = src (x, y)[0], b = src (x, y)[1];
        const Expr mr = dt::median9 ([&] (int i, int j)
                                       { return src (x + i, y + j)[0]; });
        const Expr mb = dt::median9 ([&] (int i, int j)
                                       { return src (x + i, y + j)[1]; });
        // at red and blue sites the new green is halfway between the old and
        // median estimates
        const Expr shift
            = select (is_green, 0.f, is_red, .5f * (mr - r), .5f * (mb - b));
        Func dst;
        dst (x, y) = Tuple (
            select (correct, select (is_red, r, mr) + shift, r),
            select (correct, select (color (x, y) == 2, b, mb) + shift, b));
        stages.push_back (dst);
        return dst;
      };
    const Func once = median (basic), three = median (median (once));

    const Expr interior = edge (x, y) >= 4;
    const auto refine = [&] (Func src)
      {
        Func shift, at_green, dst;
        const Expr r = src (x, y)[0], b = src (x, y)[1];
        const Expr measured = select (is_red, r, b);
        const Expr updated = _weighted (
            cfa, cfa, x, y, [&] (Expr i, Expr j)
              { return select (is_red, src (i, j)[0], src (i, j)[1]); });
        shift (x, y) = select (interior, updated - measured, 0.f);
        const auto interpolate = [&] (int ch)
          {
            Func guide;
            guide (x, y) = center - measured + src (x, y)[ch];
            return _weighted (cfa, guide, x, y, [&] (Expr i, Expr j)
                                { return src (i, j)[ch] + shift (i, j); });
          };
        at_green (x, y) = Tuple (select (interior, interpolate (0), r),
                                 select (interior, interpolate (1), b));
        const Expr cross = _weighted (
            cfa, cfa, x, y,
            [&] (Expr i, Expr j)
              {
                return select (is_red, at_green (i, j)[1], at_green (i, j)[0]);
              });
        dst (x, y) = Tuple (select (!interior, r, is_green, at_green (x, y)[0],
                                    is_red, r + shift (x, y), cross),
                            select (!interior, b, is_green, at_green (x, y)[1],
                                    is_red, cross, b + shift (x, y)));
        stages.insert (stages.end (), { shift, at_green, dst });
        return dst;
      };
    const Func first = refine (three), second = refine (first);
    const auto result = [&] (int ch)
      {
        return select (mode == 0, basic (x, y)[ch], mode == 1, once (x, y)[ch],
                       mode == 2, three (x, y)[ch], mode == 3,
                       first (x, y)[ch], second (x, y)[ch]);
      };
    const Expr red = result (0), blue = result (1);
    const Expr green = center - select (is_green, 0.f, is_red, red, blue);
    const Expr pixel
        = scale * _decode (mux (c, { green + red, green, green + blue, 0.f }));
    const dt::Ppg ppg (x, y, c, raw, color, edge);
    output (x, y, c)
        = select (c == 3, 1.f, likely (interior), pixel, ppg.pixel);

    stages.push_back (ppg.green);
    input.dim (2).set_bounds (0, 1).set_stride (1);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    Var xi, yi;
    if (get_target ().has_gpu_feature ())
      {
        // the final mode selection keeps the earlier difference planes live
        Var band;
        output.split (y, band, y, 256, TailStrategy::GuardWithIf)
            .gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        for (Func f : stages)
          f.compute_at (output, band)
              .gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      {
        const int lanes = get_target ().natural_vector_size<float> ();
        output.tile (x, y, xi, yi, 128, 64, TailStrategy::GuardWithIf)
            .vectorize (xi, lanes, TailStrategy::GuardWithIf)
            .parallel (y);
        for (Func f : stages)
          f.compute_at (output, x).vectorize (x, lanes,
                                              TailStrategy::GuardWithIf);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (DemosaicLmmse, dt_demosaic_lmmse)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
