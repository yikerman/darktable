/*
    This file is part of darktable,
    Copyright (C) 2022-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "box.h"
#include "highlights.h"
#include "reduction.h"
#include "scharr_gradient.h"

namespace
{
using namespace Halide;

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

template <typename Image>
Expr
_inside (const Image &image, Expr x, Expr y, int margin = 0)
{
  return x >= image.dim (0).min () + margin
         && x <= image.dim (0).max () - margin
         && y >= image.dim (1).min () + margin
         && y <= image.dim (1).max () - margin;
}

template <typename Image>
Expr
_extent (const Image &image, int axis)
{
  // cell (0,0) starts at the sensor origin. The extra border is symmetric
  return image.dim (axis).extent () + 2 * image.dim (axis).min ();
}

class Planes : public Generator<Planes>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<float[3]> correction{ "correction" }, clips{ "clips" };
  Output<Buffer<float, 3>> planes{ "planes" };
  Output<Buffer<int32_t, 3>> summary{ "summary" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr row = 3 * y;
    const Expr col
        = 3 * x
          + select (sensor.filters != 9 && sensor.color (0, row) != 1, 1, 0);
    const auto mean
        = dt::highlight_means<true> (input, sensor, correction, col, row);
    planes (x, y, c)
        = select (x >= 0, mux (c, { mean[0], mean[1], mean[2] }), 0.f);

    Expr count = 0;
    for (int k = 0; k < 3; k++)
      count += cast<int> (planes (x, y, k) > clips[k]);
    Func counts;
    counts (x, y, c) = select (c == 0, count, cast<int> (count == 3));
    const Func total = dt::sum_channels (get_target (), planes, counts, 2);
    summary (x, y, c) = total (c);
    planes.dim (2).set_bounds (0, 3);
    _schedule (get_target (),
               planes.bound (c, 0, 3).reorder (c, x, y).unroll (c), x, y);

    summary.dim (0).set_bounds (0, 1).set_stride (2);
    summary.dim (1).set_bounds (0, 1);
    summary.dim (2).set_bounds (0, 2).set_stride (1);
    if (get_target ().has_gpu_feature ())
      summary.gpu_single_thread ();
  }
};

class Combine : public Generator<Combine>
{
public:
  Input<Buffer<float, 3>> planes{ "planes" };
  Input<float[3]> clips{ "clips" };
  Input<int> radius{ "radius" }, recovery{ "recovery" };
  Output<Buffer<uint32_t, 3>> labels{ "labels" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr width = _extent (planes, 0), height = _extent (planes, 1);
    // the closing excludes one more row at the bottom than the flood fill
    const Expr inside = x >= 1 && x < width - 1 && y >= 1 && y < height - 2;
    Expr bits = 0;
    for (int k = 0; k < 3; k++)
      bits = bits | select (planes (x, y, k) > clips[k], 1 << k, 0);
    Func masks;
    masks (x, y) = select (inside, bits | select (bits == 7, 8, 0), 0);
    const Region bounds
        = { { planes.dim (0).min (), planes.dim (0).extent () },
            { planes.dim (1).min (), planes.dim (1).extent () } };
    const Func source
        = BoundaryConditions::constant_exterior (masks, 0, bounds);

    // both radius zero and one use a 3x3 neighborhood. The two largest
    // stencils have asymmetric outer rings
    const auto limit
        = [] (Expr r) { return mux (r, { 2, 2, 5, 13, 20, 32, 41, 61, 85 }); };
    const Expr outer = max (1, radius, recovery);
    RDom d (-outer, 2 * outer + 1, -outer, 2 * outer + 1);
    const Expr squared = d.x * d.x + d.y * d.y;
    const Expr omitted = (radius == 7 && abs (d.x) == 5 && abs (d.y) == 6)
                         || (radius == 8 && abs (d.x) == 7 && abs (d.y) == 6)
                         || (d.x == 7 && d.y == -5);
    const Expr use = select (squared <= limit (radius) && !omitted, 7, 0)
                     | select (squared <= limit (recovery), 8, 0);
    Func dilate, extended, erode;
    dilate (x, y) = 0;
    dilate (x, y) = dilate (x, y) | (source (x + d.x, y + d.y) & use);
    extended (x, y) = select (inside, dilate (x, y), 7);
    const Expr inner = max (0, radius - 3);
    RDom e (-inner, 2 * inner + 1, -inner, 2 * inner + 1);
    e.where (e.x * e.x + e.y * e.y <= limit (inner));
    erode (x, y) = 7;
    erode (x, y) = erode (x, y) & extended (x + e.x, y + e.y);
    const Expr closed = erode (x, y) | (dilate (x, y) & 8);
    labels (x, y, c)
        = select (inside && (closed & (1 << c)) != 0, Expr (1u), Expr (0u));

    labels.dim (2).set_bounds (0, 4);
    _schedule (get_target (), masks.compute_root (), x, y);
    _schedule (get_target (), dilate.compute_root (), x, y);
    _schedule (get_target (), dilate.update ().reorder (d.x, d.y, x, y), x, y);
    _schedule (get_target (), erode.compute_root (), x, y);
    _schedule (get_target (), erode.update ().reorder (e.x, e.y, x, y), x, y);
    _schedule (get_target (),
               labels.bound (c, 0, 4).reorder (c, x, y).unroll (c), x, y);
  }
};

// label flags from iop/hlreconstruct/segmentation.c. Candidate entries
// 0 and 1 are zero for background and unassigned cells
constexpr int border_bit = 0x40000, reference_bit = 0x80000;

struct Segments
{
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  GeneratorInput<float[3]> clips{ "clips" }, correction{ "correction" };
  GeneratorInput<Buffer<uint32_t, 3>> labels{ "labels" };
  GeneratorInput<Buffer<float, 3>> candidates{ "candidates" };

  struct Site
  {
    Expr color, value, clipped, candidate, reference;
  };

  Site
  sample (Expr x, Expr y) const
  {
    const Func raw = BoundaryConditions::repeat_edge (input);
    const Func ids = BoundaryConditions::repeat_edge (labels);
    const Expr color = clamp (sensor.color (x, y), 0, 2);
    const Expr label = cast<int> (ids (x / 3, y / 3, color));
    const Expr id
        = clamp (label & (border_bit - 1), 0, candidates.dim (0).max ());
    const Expr value = max (0.f, raw (x, y, 0));
    const Expr clipped
        = _inside (input, x, y, 1)
          && value > mux (color, { clips[0], clips[1], clips[2] });
    return { color, value, clipped, candidates (id, 0, color),
             candidates (id, 1, color) };
  }

  Expr
  restore (Expr x, Expr y, const Site &s) const
  {
    const auto mean
        = dt::highlight_means<false> (input, sensor, correction, x - 1, y - 1);
    const Expr adjusted
        = dt::opponent_mean (mean, s.color) + s.candidate - s.reference;
    return max (s.value, adjusted * adjusted * adjusted);
  }
};

class Luminance : public Generator<Luminance>
{
public:
  Segments image;
  Input<Buffer<float, 3>> planes{ "planes" };
  Input<float[3]> wb{ "wb" };
  Input<float> infinity{ "infinity" };
  Output<Buffer<float, 3>> luminance{ "luminance" }, distance{ "distance" };

  void
  generate ()
  {
    Var x, y, c;
    Func rgb;
    rgb (x, y, c) = planes (x, y, c);
    // the last restored site of each color in raster order sets the cell's
    // luminance
    RDom site (0, 3, 0, 3);
    const Expr u = 3 * x + site.x, v = 3 * y + site.y;
    const auto sample = image.sample (u, v);
    site.where (sample.clipped && sample.candidate != 0.f);
    rgb (x, y, sample.color) = image.restore (u, v, sample);

    const Expr i = clamp (x, 1, max (1, _extent (planes, 0) - 2));
    const Expr j = clamp (y, 1, max (1, _extent (planes, 1) - 2));
    Func gray;
    gray (x, y) = (rgb (i, j, 0) * wb[0] + rgb (i, j, 1) * wb[1]
                   + rgb (i, j, 2) * wb[2])
                  / 3.f;
    const Region bounds
        = { { planes.dim (0).min (), planes.dim (0).extent () },
            { planes.dim (1).min (), planes.dim (1).extent () } };
    const Func source
        = BoundaryConditions::constant_exterior (gray, 0.f, bounds);
    luminance (x, y, c)
        = clamp (dt::highlight_blur (source, x, y, 1.2f), 0.f, 20.f);
    distance (x, y, c) = select (image.labels (x, y, 3) == 1, infinity, 0.f);

    _schedule (
        get_target (),
        rgb.compute_root ().bound (c, 0, 3).reorder (c, x, y).unroll (c), x,
        y);
    _schedule (get_target (), rgb.update ().reorder (site.x, site.y, x, y), x,
               y);
    _schedule (get_target (), gray.compute_root (), x, y);
    _schedule (get_target (), luminance.bound (c, 0, 1), x, y);
    _schedule (get_target (), distance.bound (c, 0, 1), x, y);
  }
};

class Initial : public Generator<Initial>
{
public:
  Input<Buffer<float, 3>> luminance{ "luminance" }, distance{ "distance" },
      planes{ "planes" };
  Output<Buffer<float, 3>> gradient{ "gradient" };

  void
  generate ()
  {
    Var x, y, c;
    Func gray;
    gray (x, y) = luminance (x, y, 0);
    const Expr d = distance (x, y, 0);
    const Expr inside = x >= 2 && y >= 2 && x < _extent (luminance, 0) - 2
                        && y < _extent (luminance, 1) - 2;
    // the one-cell rim carries the blue opponent estimate into the gradient
    // blur
    const Expr i = clamp (x, 1, max (1, _extent (planes, 0) - 2));
    const Expr j = clamp (y, 1, max (1, _extent (planes, 1) - 2));
    const Expr rim = .5f * (planes (i, j, 0) + planes (i, j, 1));
    gradient (x, y, c)
        = select (!inside, rim, d > 0.f && d < 2.f,
                  4.f * dt::scharr_gradient (luminance, gray, x, y), 0.f);
    _schedule (get_target (), gradient.bound (c, 0, 1), x, y);
  }
};

class Smooth : public Generator<Smooth>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<uint32_t, 3>> labels{ "labels" };
  Input<uint32_t> id{ "id" };
  Input<int> radius{ "radius" };
  Input<float> strength{ "strength" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func src;
    src (x, y, c) = input (x, y, c);
    const Func mean = dt::box_mean (get_target (), input, src, radius, 1, 2);
    output (x, y, c) = select (labels (x, y, c) == id,
                               strength * mean (x, y, c), src (x, y, c));
    _schedule (get_target (), output.bound (c, 0, 1), x, y);
  }
};

class Blur : public Generator<Blur>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func pixels = BoundaryConditions::constant_exterior (input, 0.f);
    Func src;
    src (x, y) = pixels (x, y, 0);
    output (x, y, c) = clamp (dt::highlight_blur (src, x, y, 1.2f), 0.f, 20.f);
    _schedule (get_target (), output.bound (c, 0, 1), x, y);
  }
};

class Render : public Generator<Render>
{
public:
  Segments image;
  Input<Buffer<float, 3>> opposed{ "opposed" }, distance{ "distance" },
      gradient{ "gradient" };
  Input<float> strength{ "strength" }, shift{ "shift" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func source = BoundaryConditions::constant_exterior (opposed, 0.f);
    output (x, y, c) = source (x, y, c);
    RDom r (output.dim (0).min (), output.dim (0).extent (),
            output.dim (1).min (), output.dim (1).extent ());
    const auto sample = image.sample (r.x, r.y);
    r.where (sample.clipped && (sample.candidate != 0.f || strength != 0.f));
    const Expr base
        = select (sample.candidate != 0.f, image.restore (r.x, r.y, sample),
                  source (r.x, r.y, 0));
    const Expr u
        = clamp (r.x / 3, distance.dim (0).min (), distance.dim (0).max ());
    const Expr v
        = clamp (r.y / 3, distance.dim (1).min (), distance.dim (1).max ());
    const Expr effect = strength / (1.f + exp (shift - distance (u, v, 0)));
    output (r.x, r.y, 0) = base + max (0.f, gradient (u, v, 0) * effect);

    _schedule (get_target (), output.bound (c, 0, 1), x, y);
    if (get_target ().has_gpu_feature ())
      {
        RVar xi, yi;
        output.update ().gpu_tile (r.x, r.y, xi, yi, 16, 16,
                                   TailStrategy::GuardWithIf);
      }
    else
      output.update ().parallel (r.y);
  }
};

class Display : public Generator<Display>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<Buffer<uint32_t, 3>> labels{ "labels" };
  Input<Buffer<float, 3>> candidates{ "candidates" }, luminance{ "luminance" },
      gradient{ "gradient" };
  Input<int> mode{ "mode" };
  Input<float> strength{ "strength" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func ids = BoundaryConditions::repeat_edge (labels);
    const Func light = BoundaryConditions::repeat_edge (luminance);
    const Func recovery = BoundaryConditions::repeat_edge (gradient);
    const Expr color = clamp (sensor.color (x, y), 0, 2);
    const Expr label = cast<int> (ids (x / 3, y / 3, color));
    const Expr id
        = clamp (label & (border_bit - 1), 0, candidates.dim (0).max ());
    const Expr all = cast<int> (ids (x / 3, y / 3, 3)) & (border_bit - 1);
    const Expr interior = _inside (input, x, y, 1);
    const Expr combine
        = select (id <= 1, 0.f, (label & border_bit) != 0, 1.f, .6f);
    const Expr effect
        = select (all > 1, strength * recovery (x / 3, y / 3, 0), 0.f);

    // a marker survives its own write and later writes in raster order
    Func marker;
    const Expr visible
        = x > output.dim (0).min () + 2 && x <= output.dim (0).max () - 2
          && y > output.dim (1).min () + 2 && y <= output.dim (1).max () - 2;
    marker (x, y)
        = cast<float> (interior && visible && (label & reference_bit) != 0);
    const Expr marked = select (marker (x, y) != 0.f, 1.f,
                                candidates (id, 0, color) > 1e-9f, .6f, 0.f);
    const Expr later = marker (x + 1, y) + marker (x - 1, y + 1)
                       + marker (x, y + 1) + marker (x + 1, y + 1);
    const Expr base = min (.2f, .2f * light (x / 3, y / 3, 0));
    const Expr overlay
        = select (mode == 1, combine, mode == 2, marked, effect);
    const Expr value = base + select (interior, overlay, 0.f)
                       + select (mode == 2, later, 0.f);
    output (x, y, c) = select (_inside (input, x, y), value, 0.f);
    _schedule (get_target (), output.bound (c, 0, 1), x, y);
    if (get_target ().has_gpu_feature ())
      _schedule (get_target (), marker.compute_root (), x, y);
    else
      marker.compute_at (output, y).vectorize (
          x, get_target ().natural_vector_size<float> (),
          TailStrategy::GuardWithIf);
  }
};
}

HALIDE_REGISTER_GENERATOR (Planes, dt_highlights_planes)
HALIDE_REGISTER_GENERATOR (Combine, dt_highlights_combine)
HALIDE_REGISTER_GENERATOR (Luminance, dt_highlights_luminance)
HALIDE_REGISTER_GENERATOR (Initial, dt_highlights_initial)
HALIDE_REGISTER_GENERATOR (Smooth, dt_highlights_smooth)
HALIDE_REGISTER_GENERATOR (Blur, dt_highlights_blur)
HALIDE_REGISTER_GENERATOR (Render, dt_highlights_render)
HALIDE_REGISTER_GENERATOR (Display, dt_highlights_display)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
