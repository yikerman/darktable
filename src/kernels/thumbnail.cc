/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "pointwise.h"
#include <type_traits>
#include <utility>

namespace
{
using namespace Halide;

template <int channels = 4, typename Input, typename Output>
static void
_schedule (const Target &target, Input &input, Output &output, Func total,
           Var x, Var y, Var c)
{
  input.dim (0).set_min (0);
  input.dim (1).set_min (0);
  input.dim (2).set_bounds (0, 1).set_stride (1);
  if constexpr (channels == 4)
    dt::interleaved_rgba (output);
  else
    output.dim (2).set_bounds (0, 1).set_stride (1);
  output.bound (c, 0, channels).reorder (c, x, y).unroll (c);
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      total.compute_at (output, xi);
    }
  else
    {
      output.parallel (y);
      total.compute_at (output, x);
    }
}

struct Axis
{
  Expr position, weight, norm;

  Axis (Expr coordinate, Expr extent, Expr i, Expr samples, int cell)
  {
    const Expr left = cast<int> (coordinate);
    const Expr fraction = coordinate - left;
    const Expr start = min (left, (extent - 3 * cell) / cell);
    const Expr count = min (samples, (extent - 3 * cell + 1) / cell - start);
    const Expr full = count == samples;
    position = (start + i) * cell;
    weight = select (i == 0, 1.f - fraction, i <= count, 1.f, full, fraction,
                     0.f);
    // even monochrome counts pixel pairs when a footprint is clipped
    norm = select (full, samples + 1.f, (count * cell) / 2 + 1.f - fraction);
  }
};

struct BayerOrigin
{
  Expr left, top;

  explicit BayerOrigin (Expr filters)
  {
    const Expr first = select (dt::bayer_color (1, 0, filters) == 1, 0, 1);
    top = select (dt::bayer_color (first, 0, filters) == 0, 0, 1);
    left = first ^ top;
  }
};

enum class Preview
{
  Mono,
  Bayer,
  Mosaic
};

template <Preview mode> class Thumbnail : public Generator<Thumbnail<mode>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float> step{ "step" };
  GeneratorInput<uint32_t> filters{ "filters" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    constexpr int cell = mode == Preview::Mono ? 1 : 2;
    const Expr stride = step / cell;
    const Expr samples = cast<int> (stride + .5f);
    RDom r (0, samples + 2, 0, samples + 2);
    const Axis u (x * stride, input.dim (0).extent (), r.x, samples, cell);
    const Axis v (y * stride, input.dim (1).extent (), r.y, samples, cell);
    const Expr weight = u.weight * v.weight, norm = u.norm * v.norm;
    const Func raw = BoundaryConditions::repeat_edge (input);
    Func total;
    if constexpr (cell == 1)
      {
        total (x, y) += weight * raw (u.position, v.position, 0);
        output (x, y, c)
            = select (c == 3, 0.f, max (0.f, total (x, y)) / norm);
      }
    else
      {
        const BayerOrigin origin (filters);
        const Expr i = u.position + origin.left, j = v.position + origin.top;
        if constexpr (mode == Preview::Mosaic)
          {
            total (x, y) += weight
                            * raw (i + ((x + origin.left) & 1),
                                   j + ((y + origin.top) & 1), 0);
            output (x, y, c) = total (x, y) / norm;
          }
        else
          {
            total (x, y)
                += Tuple (weight * raw (i, j, 0),
                          weight * (raw (i + 1, j, 0) + raw (i, j + 1, 0)),
                          weight * raw (i + 1, j + 1, 0));
            const Expr value
                = mux (c, { total (x, y)[0], .5f * total (x, y)[1],
                            total (x, y)[2], 0.f });
            output (x, y, c) = max (0.f, value) / norm;
          }
      }
    _schedule<mode == Preview::Mosaic ? 1 : 4> (this->get_target (), input,
                                                output, total, x, y, c);
  }
};

class XTrans : public Generator<XTrans>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> step{ "step" };
  dt::Sensor sensor;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr cells = max (1, cast<int> (step / 3.f)) + 1;
    const auto start = [&] (Expr p, Expr extent)
      { return clamp (cast<int> ((p - .5f) * step + .5f), 0, extent - 3); };
    const Expr width = max (3, input.dim (0).extent ()),
               height = max (3, input.dim (1).extent ());
    const Expr left = start (x, width), top = start (y, height);
    const Expr cols = min (cells, (width - left) / 3),
               rows = min (cells, (height - top) / 3);
    RDom r (0, 3 * cells, 0, 3 * cells);
    r.where (r.x < 3 * cols && r.y < 3 * rows);
    const Expr u = left + r.x, v = top + r.y;
    const Expr color = sensor.color (u, v);
    const Func raw = BoundaryConditions::repeat_edge (input);
    const Expr sample = raw (u, v, 0);
    Func total;
    total (x, y) += Tuple (select (color == 0, sample, 0.f),
                           select (color == 1, sample, 0.f),
                           select (color == 2, sample, 0.f));
    // use the average 2:5:2 ratio across the 3x3 cell phases
    const Expr value
        = mux (c, { total (x, y)[0], total (x, y)[1], total (x, y)[2], 0.f });
    output (x, y, c)
        = max (0.f, value) / (cols * rows * select (c == 1, 5, 2));

    _schedule (get_target (), input, output, total, x, y, c);
  }
};

// box edges are discrete. Store the centers before adding the radius so
// contraction cannot move an entire row across a sample boundary. The
// horizontal scan advances by repeated addition in the original grid
static std::pair<Func, Func>
_centers (const Target &device, Expr step, Expr last)
{
  Func column, row;
  Var x, y;
  RDom i (1, last);
  column (x) = 0.f;
  column (i) = column (i - 1) + step;
  row (y) = y * step;
  column.compute_root ();
  row.compute_root ();
  if (device.has_gpu_feature ())
    {
      Var yi;
      column.gpu_single_thread ();
      column.update ().gpu_single_thread ();
      row.gpu_tile (y, yi, 64, TailStrategy::GuardWithIf);
    }
  return { column, row };
}

class MosaicBayer : public Generator<MosaicBayer>
{
public:
  Input<Buffer<uint16_t, 3>> input{ "input" };
  Input<float> step{ "step" };
  Input<uint32_t> filters{ "filters" };
  Output<Buffer<uint16_t, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const BayerOrigin origin (filters);
    const auto [column, row]
        = _centers (get_target (), step, output.dim (0).max ());
    const Expr span = cast<int> (ceil (step)) + 1;
    RDom r (0, span, 0, span);
    const auto cells = [&] (Expr center, Expr extent, Expr offset)
      {
        const Expr first
            = (clamp (cast<int> (floor (center - step)), 0, extent - 3) & ~1)
              + offset;
        const Expr end = min (extent - 1, cast<int> (ceil (center + step)));
        return std::make_pair (first, max (1, (end - first + 1) / 2));
      };
    const auto [left, cols]
        = cells (column (x), input.dim (0).extent (), origin.left);
    const auto [top, rows]
        = cells (row (y), input.dim (1).extent (), origin.top);
    r.where (r.x < cols && r.y < rows);
    const Expr i = left + 2 * r.x, j = top + 2 * r.y;
    const Expr dx = (x + origin.left) & 1, dy = (y + origin.top) & 1;
    // only a two-green CFA contributes the opposite diagonal site as well
    const Expr pair = dt::bayer_color (x, y, filters)
                      == dt::bayer_color (x ^ 1, y ^ 1, filters);
    const Func raw = BoundaryConditions::repeat_edge (input);
    Func total;
    total (x, y) += cast<uint32_t> (raw (i + dx, j + dy, 0))
                    + select (pair, raw (i + 1 - dx, j + 1 - dy, 0), 0);
    output (x, y, c) = cast<uint16_t> (
        total (x, y) / cast<uint32_t> (cols * rows * select (pair, 2, 1)));
    _schedule<1> (get_target (), input, output, total, x, y, c);
  }
};

template <typename T> class MosaicXTrans : public Generator<MosaicXTrans<T>>
{
public:
  GeneratorInput<Buffer<T, 3>> input{ "input" };
  GeneratorInput<float> step{ "step" };
  dt::Sensor sensor;
  GeneratorOutput<Buffer<T, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const auto [column, row]
        = _centers (this->get_target (), step, output.dim (0).max ());
    const Expr span = cast<int> (ceil (step * 2.f)) + 1;
    RDom r (0, span, 0, span);
    const auto tap = [&] (Expr center, Expr extent, Expr k)
      {
        // ties round up. Add the half pixel after conversion to keep the box
        // edge intact
        const auto nearest
            = [] (Expr v) { return (cast<int> (2.f * v) + 1) / 2; };
        const Expr first = clamp (nearest (center - step), 0, extent - 1);
        const Expr last = min (extent - 1, nearest (center + step));
        r.where (first + k <= last);
        return first + k;
      };
    const Expr i = tap (column (x), input.dim (0).extent (), r.x);
    const Expr j = tap (row (y), input.dim (1).extent (), r.y);
    r.where (sensor.color (i, j) == sensor.color (x, y));
    const Func raw = BoundaryConditions::repeat_edge (input);
    using Sum = std::conditional_t<std::is_same_v<T, float>, float, uint32_t>;
    Func total;
    total (x, y) += Tuple (cast<Sum> (raw (i, j, 0)), 1);
    output (x, y, c)
        = cast<T> (total (x, y)[0] / cast<Sum> (max (1, total (x, y)[1])));
    _schedule<1> (this->get_target (), input, output, total, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Thumbnail<Preview::Mono>, dt_thumbnail_mono)
HALIDE_REGISTER_GENERATOR (Thumbnail<Preview::Bayer>, dt_thumbnail_bayer)
HALIDE_REGISTER_GENERATOR (XTrans, dt_thumbnail_xtrans)
HALIDE_REGISTER_GENERATOR (MosaicBayer, dt_mosaic_bayer_u16)
HALIDE_REGISTER_GENERATOR (Thumbnail<Preview::Mosaic>, dt_mosaic_bayer_float)
HALIDE_REGISTER_GENERATOR (MosaicXTrans<uint16_t>, dt_mosaic_xtrans_u16)
HALIDE_REGISTER_GENERATOR (MosaicXTrans<float>, dt_mosaic_xtrans_float)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
