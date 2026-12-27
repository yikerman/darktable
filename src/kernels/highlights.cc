/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "highlights.h"
#include "pointwise.h"

#include <cmath>

namespace
{
using namespace Halide;

template <typename Image>
void
_layout (Image &image, Expr channels)
{
  image.dim (0).set_stride (channels);
  image.dim (2).set_bounds (0, channels).set_stride (1);
}

template <typename Stage>
void
_schedule (const Target &target, Stage stage, Var x, Var y)
{
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      stage.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    stage
        .vectorize (x, target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}

template <typename Values>
Expr
_rgb (const Values &values, Expr color)
{
  return mux (color, { values[0], values[1], values[2] });
}

template <typename Image>
Expr
_inside (const Image &image, Expr x, Expr y, int margin = 0)
{
  return x >= image.dim (0).min () + margin
         && x <= image.dim (0).max () - margin
         && y >= image.dim (1).min () + margin
         && y <= image.dim (1).max () - margin;
}

class Clip : public Generator<Clip>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<float[4]> clips{ "clips" };
  Input<int> visualize{ "visualize" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func src = BoundaryConditions::constant_exterior (input, 0.f);
    const Expr linear = sensor.filters == 0;
    const Expr color = select (linear, c, sensor.color (x, y));
    const Expr threshold
        = mux (color, { clips[0], clips[1], clips[2], clips[3] });
    const Expr value = src (x, y, c);
    const Expr display
        = select (c == 3, 0.f, value < threshold, .2f * value, 1.f);
    output (x, y, c)
        = select (!_inside (input, x, y), 0.f, c == 3, value, visualize != 0,
                  display, min (value, threshold));
    const Expr channels = select (linear, 4, 1);
    _layout (input, channels);
    _layout (output, channels);
    _schedule (get_target (), output.reorder (c, x, y), x, y);
  }
};

class Raster : public Generator<Raster>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<float[4]> clips{ "clips" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr linear = sensor.filters == 0;
    const Expr color = sensor.color (x, y);
    const Expr threshold
        = mux (color, { clips[0], clips[1], clips[2], clips[3] });
    const auto excess = [] (Expr value, Expr level)
      {
        const Expr ref = max (.5f, .95f * level);
        return (value - ref) / ref;
      };
    const Expr last = input.dim (2).max ();
    Expr rgb = 0.f;
    for (int i = 0; i < 3; ++i)
      rgb = max (rgb, excess (input (x, y, min (i, last)), clips[i]));
    Func coverage;
    coverage (x, y)
        = select (linear, rgb, max (0.f, excess (input (x, y, 0), threshold)));
    const Func src = BoundaryConditions::constant_exterior (
        coverage, 0.f,
        { { input.dim (0).min (), input.dim (0).extent () },
          { input.dim (1).min (), input.dim (1).extent () } });

    output (x, y, c) = clamp (dt::highlight_blur (src, x, y, 1.f), 0.f, 1.f);
    _layout (input, select (linear, 4, 1));
    _layout (output, 1);
    _schedule (get_target (), coverage.compute_root (), x, y);
    _schedule (get_target (), output.bound (c, 0, 1), x, y);
  }
};

struct Opposed
{
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  GeneratorInput<float[3]> clips{ "clips" }, correction{ "correction" };

  template <bool linear>
  Expr
  reference (Expr x, Expr y, Expr color) const
  {
    std::array<Expr, 3> means;
    if constexpr (linear)
      {
        for (int c = 0; c < 3; ++c)
          means[c] = pow (max (0.f, input (x, y, c)), 1.f / 3.f);
      }
    else
      means = dt::highlight_means<false> (input, sensor, correction, x - 1,
                                          y - 1);
    const Expr avg = dt::opponent_mean (means, color);
    return avg * avg * avg;
  }
};

template <bool linear> class Analyze : public Generator<Analyze<linear>>
{
public:
  Opposed op;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Target device_target = this->get_target ();
    const auto &in = op.input;
    const Expr width = in.dim (0).extent (), height = in.dim (1).extent ();
    const Expr left = in.dim (0).min (), top = in.dim (1).min ();
    const Expr mw = max (width / 3, 1), mh = max (height / 3, 1);
    _layout (op.input, linear ? 4 : 1);

    // only the linear mask includes the trailing incomplete cells
    Func mask;
    constexpr int span = linear ? 5 : 3;
    RDom tap (0, span, 0, span);
    const Expr u
        = left
          + min (3 * x + tap.x, select (x == mw - 1, width - 1, 3 * x + 2));
    const Expr v
        = top
          + min (3 * y + tap.y, select (y == mh - 1, height - 1, 3 * y + 2));
    const Func src = BoundaryConditions::repeat_edge (in);
    Expr bits = 0;
    if constexpr (linear)
      {
        for (int k = 0; k < 3; ++k)
          bits = bits | select (src (u, v, k) >= op.clips[k], 1 << k, 0);
      }
    else
      {
        const Expr channel = op.sensor.color (u, v);
        bits = select (src (u, v, 0) >= _rgb (op.clips, channel), 1 << channel,
                       0);
      }
    mask (x, y) = 0;
    mask (x, y) = mask (x, y) | bits;
    _schedule (device_target, mask.compute_root (), x, y);
    _schedule (device_target, mask.update ().reorder (tap.x, tap.y, x, y), x,
               y);

    Func dilated;
    const Expr interior = x >= 3 && x < mw - 3 && y >= 3 && y < mh - 3;
    Expr near = 0;
    for (int j = -3; j <= 3; ++j)
      for (int i = -3; i <= 3; ++i)
        if (std::abs (i) + std::abs (j) <= 5)
          near = near
                 | mask (clamp (x + i, 0, mw - 1), clamp (y + j, 0, mh - 1));
    dilated (x, y) = select (interior, near, mask (x, y));
    _schedule (device_target, dilated.compute_root (), x, y);

    // reduce columns independently, keeping sums, counts and the clipping flag
    // together
    Func column, total;
    RDom rows (top, height), columns (left, width);
    const Expr flags = dilated (min ((x - left) / 3, mw - 1),
                                min ((rows - top) / 3, mh - 1));
    rows.where (flags != 0);
    const Expr channel = op.sensor.color (x, rows);
    const Expr ref = op.reference<linear> (x, rows, channel);
    const Tuple zero (0.f, 0.f, 0.f, 0, 0, 0, 0);
    column (x) = zero;
    Tuple partial = column (x);
    for (int k = 0; k < 3; ++k)
      {
        const Expr value = in (x, rows, linear ? k : 0);
        const Expr active = linear ? _inside (in, x, rows, 3) : channel == k;
        const Expr take = active && (flags & (1 << k)) != 0
                          && value > .2f * op.clips[k] && value < op.clips[k];
        const Expr estimate = linear ? op.reference<linear> (x, rows, k) : ref;
        partial[k] += select (take, value - estimate, 0.f);
        partial[k + 3] += cast<int> (take);
      }
    // only the presence of clipping matters here. Halide can factor a
    // maximum together with the sums, but cannot factor bitwise OR
    partial[6] = max (partial[6], flags);
    column (x) = partial;
    total () = zero;
    Tuple sum = total ();
    for (int k = 0; k < 6; ++k)
      sum[k] += column (columns)[k];
    sum[6] = max (sum[6], column (columns)[6]);
    total () = sum;

    // keep the seven accumulators local until the whole strip is complete
    Func partials = column.in ().compute_root ();
    if (device_target.has_gpu_feature ())
      {
        Var xi, stripe, yi;
        RVar block, row;
        Func strip
            = column.update ()
                  .split (rows, block, row, 64, TailStrategy::GuardWithIf)
                  .rfactor (block, stripe);
        Func strips = strip.in ().compute_root ();
        strips.gpu_tile (x, stripe, xi, yi, 128, 1, TailStrategy::GuardWithIf);
        strip.compute_at (strips, xi);
        partials.gpu_tile (x, xi, 128, TailStrategy::GuardWithIf);
        column.compute_at (partials, xi);
      }
    else
      {
        partials.parallel (x);
        column.compute_at (partials, x);
      }

    Expr avg[3];
    for (int k = 0; k < 3; ++k)
      {
        const Expr n = total ()[k + 3];
        avg[k] = select (n > (linear ? 30 : 100), total ()[k] / n, 0.f);
      }
    output (x, y, c)
        = mux (c, { avg[0], avg[1], avg[2], cast<float> (total ()[6] != 0) });
    dt::interleaved_rgba (output);
    output.dim (0).set_bounds (0, 1);
    output.dim (1).set_bounds (0, 1);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    if (device_target.has_gpu_feature ())
      output.gpu_single_thread ();
    total.compute_at (output, x);
  }
};

template <bool linear>
class Reconstruct : public Generator<Reconstruct<linear>>
{
public:
  Opposed op;
  GeneratorInput<Buffer<float, 3>> analysis{ "analysis" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr channel = linear ? Expr (c) : op.sensor.color (x, y);
    const Expr threshold = _rgb (op.clips, channel);
    const Expr chroma = analysis (0, 0, clamp (channel, 0, 2));
    const Func src = BoundaryConditions::constant_exterior (op.input, 0.f);
    const Expr sample = src (x, y, c);
    const Expr value = linear ? max (0.f, sample) : sample;
    const Expr estimate = op.reference<linear> (x, y, channel);
    output (x, y, c)
        = select (!_inside (op.input, x, y), 0.f, c == 3, sample,
                  value >= threshold, max (value, estimate + chroma), value);
    dt::interleaved_rgba (analysis);
    _layout (op.input, linear ? 4 : 1);
    _layout (output, linear ? 4 : 1);
    _schedule (
        this->get_target (),
        output.bound (c, 0, linear ? 4 : 1).reorder (c, x, y).unroll (c), x,
        y);
  }
};

template <bool xtrans> class Lch : public Generator<Lch<xtrans>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  GeneratorInput<float> clip{ "clip" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _layout (input, 1);
    _layout (output, 1);
    const Func src = BoundaryConditions::repeat_edge (input);
    const auto color = [&] (Expr u, Expr v)
      {
        return xtrans ? sensor.color (u, v)
                      : dt::bayer_color (u, v, sensor.filters);
      };
    Expr peak[3], base[3];
    Expr clipped = cast<bool> (0);
    Expr interior;
    if constexpr (xtrans)
      {
        interior = _inside (input, x, y, 2);
        // reconstruct only if every 3x3 block touching this site contains a
        // clipped sample
        clipped = cast<bool> (1);
        for (int j = -2; j <= 0; ++j)
          for (int i = -2; i <= 0; ++i)
            {
              Expr any = cast<bool> (0);
              for (int v = 0; v < 3; ++v)
                for (int u = 0; u < 3; ++u)
                  any = any || src (x + i + u, y + j + v, 0) > clip;
              clipped = clipped && any;
            }
        for (int k = 0; k < 3; ++k)
          {
            Expr sum = 0.f, count = 0;
            peak[k] = -std::numeric_limits<float>::max ();
            for (int j = -1; j <= 1; ++j)
              for (int i = -1; i <= 1; ++i)
                {
                  const Expr take = color (x + i, y + j) == k;
                  const Expr value = src (x + i, y + j, 0);
                  sum += select (take, value, 0.f);
                  count += cast<int> (take);
                  peak[k] = select (take, max (peak[k], value), peak[k]);
                }
            base[k] = min (sum / count, clip);
          }
      }
    else
      {
        interior = x < input.dim (0).max () && y < input.dim (1).max ();
        Expr low = std::numeric_limits<float>::max ();
        peak[0] = peak[2] = 0.f;
        peak[1] = -std::numeric_limits<float>::max ();
        for (int j = 0; j <= 1; ++j)
          for (int i = 0; i <= 1; ++i)
            {
              const Expr value = src (x + i, y + j, 0);
              const Expr channel = color (x + i, y + j);
              clipped = clipped || value > clip;
              peak[0] = select (channel == 0, value, peak[0]);
              peak[2] = select (channel == 2, value, peak[2]);
              peak[1] = select (channel == 1, max (peak[1], value), peak[1]);
              low = select (channel == 1, min (low, value), low);
            }
        base[0] = min (peak[0], clip);
        base[1] = min (low, clip);
        base[2] = min (peak[2], clip);
      }
    const Expr L = (peak[0] + peak[1] + peak[2]) / 3.f;
    const Expr C = std::sqrt (3.f) * (peak[0] - peak[1]);
    const Expr H = 2.f * peak[2] - peak[1] - peak[0];
    const Expr Co = std::sqrt (3.f) * (base[0] - base[1]);
    const Expr Ho = 2.f * base[2] - base[1] - base[0];
    const Expr ratio
        = select (peak[0] != peak[1] && peak[1] != peak[2],
                  sqrt ((Co * Co + Ho * Ho) / (C * C + H * H)), 1.f);
    const Expr ch = C * ratio / std::sqrt (12.f);
    const Expr hue = H * ratio;
    const Expr result
        = mux (color (x, y),
               { L - hue / 6.f + ch, L - hue / 6.f - ch, L + hue / 3.f });
    const Expr value = input (x, y, 0);
    output (x, y, c)
        = select (!interior, min (clip, value), clipped, result, value);
    _schedule (this->get_target (), output.bound (c, 0, 1), x, y);
  }
};

class Inpaint : public Generator<Inpaint>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<float[3]> clips{ "clips" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _layout (input, 1);
    _layout (output, 1);
    const Func src = BoundaryConditions::repeat_edge (input);
    const Expr xtrans = sensor.filters == 9;
    const Expr ceiling = max (clips[0], clips[1], clips[2]);
    Func sum;
    sum (x, y) = 0.f;
    for (int pass = 0; pass < 4; ++pass)
      {
        const bool vertical = pass >= 2;
        const int dir = (pass & 1) ? -1 : 1;
        const int dx = vertical ? 0 : dir, dy = vertical ? dir : 0;
        const auto axis = input.dim (vertical ? 1 : 0);
        RDom step (1, max (0, axis.extent () - 2));
        const Expr k = dir > 0 ? axis.min () + step : axis.max () - step;
        const Expr u = vertical ? Expr (x) : k, v = vertical ? k : Expr (y);
        const Expr nx = u + dx, ny = v + dy;
        const Expr f = sensor.color (u, v), next = sensor.color (nx, ny);
        const Expr value = src (u, v, 0), other = src (nx, ny, 0);
        const Expr clip = _rgb (clips, f);
        const Expr odd = ((k - axis.min ()) & 1) != 0;

        // Bayer has one ratio per line. X-Trans uses the three unordered color
        // pairs, whose distinct channel sums are RG=1, RB=2 and GB=3
        Func scan;
        scan (x, y) = Tuple (1.f, 1.f, 1.f, 0.f);
        const auto before
            = scan (vertical ? u : u - dx, vertical ? v - dy : v);
        const Expr valid = value > 1e-5f && value < clip && other > 1e-5f
                           && other < _rgb (clips, next)
                           && (!xtrans || f != next);
        const Expr pair = select (xtrans, f + next, 1);
        const Expr sample = select (select (xtrans, f < next, odd),
                                    value / other, other / value);
        Expr ratio[3];
        for (int i = 0; i < 3; ++i)
          ratio[i] = select (valid && pair == i + 1,
                             .25f * (3.f * before[i] + sample), before[i]);

        // at the start of an X-Trans green block the useful neighbor is
        // diagonal
        const Expr diagonal
            = sensor.color (nx - vertical, ny - !vertical) != f;
        const Expr offset
            = select (xtrans && f == next, select (diagonal, -1, 1), 0);
        const Expr sx = nx + (vertical ? offset : 0),
                   sy = ny + (vertical ? 0 : offset);
        const Expr neighbor_color = sensor.color (sx, sy),
                   neighbor = src (sx, sy, 0);
        const Expr factor
            = _rgb (ratio, select (xtrans, f + neighbor_color - 1, 0));
        const Expr estimate = select (select (xtrans, f < neighbor_color, odd),
                                      neighbor * factor, neighbor / factor);
        const Expr limit = max (clip, _rgb (clips, neighbor_color));
        const Expr add
            = select (neighbor >= _rgb (clips, neighbor_color) - 1e-5f, limit,
                      xtrans, min (estimate, limit), estimate);
        scan (u, v) = Tuple (ratio[0], ratio[1], ratio[2], sum (u, v) + add);
        scan.bound (x, input.dim (0).min (), input.dim (0).extent ())
            .bound (y, input.dim (1).min (), input.dim (1).extent ());
        _schedule (get_target (), scan.compute_root (), x, y);
        const Var line = vertical ? x : y;
        auto update = scan.update ().reorder (step, line);
        if (get_target ().has_gpu_feature ())
          {
            Var li;
            update.gpu_tile (line, li, 64, TailStrategy::GuardWithIf);
          }
        else
          update.parallel (line);
        Func accumulated;
        accumulated (x, y) = scan (x, y)[3];
        sum = accumulated;
      }

    const Expr value = input (x, y, 0);
    const Expr clipped = value >= _rgb (clips, sensor.color (x, y)) - 1e-5f;
    const Expr result = select (_inside (input, x, y, 1) && clipped,
                                .25f * sum (x, y), value);
    output (x, y, c) = select (xtrans, min (ceiling, result), result);
    _schedule (get_target (), output.bound (c, 0, 1), x, y);
  }
};
}

HALIDE_REGISTER_GENERATOR (Clip, dt_highlights_clip)
HALIDE_REGISTER_GENERATOR (Raster, dt_highlights_raster)
HALIDE_REGISTER_GENERATOR (Analyze<false>, dt_highlights_analyze)
HALIDE_REGISTER_GENERATOR (Analyze<true>, dt_highlights_analyze_linear)
HALIDE_REGISTER_GENERATOR (Reconstruct<false>, dt_highlights_opposed)
HALIDE_REGISTER_GENERATOR (Reconstruct<true>, dt_highlights_opposed_linear)
HALIDE_REGISTER_GENERATOR (Lch<false>, dt_highlights_lch)
HALIDE_REGISTER_GENERATOR (Lch<true>, dt_highlights_lch_xtrans)
HALIDE_REGISTER_GENERATOR (Inpaint, dt_highlights_inpaint)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
