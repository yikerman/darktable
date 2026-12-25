/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gaussian.h"
#include "pointwise.h"
#include "wavelet.h"

namespace
{
using namespace Halide;

class Layer : public Generator<Layer>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, alpha{ "alpha" };
  Input<int> clear{ "clear" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c) = select (
        c == 3, select (clear != 0, 0.f, alpha (x, y, 3)), input (x, y, c));
    dt::interleaved_rgba (alpha);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class Wavelet : public Generator<Wavelet>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> step{ "step" };
  Output<Buffer<float, 3>> low{ "low" }, high{ "high" };

  void
  generate ()
  {
    Var x, y, c;
    const Func blur = dt::wavelet_low (input, step);
    low (x, y, c) = blur (x, y, c);
    high (x, y, c) = input (x, y, c) - low (x, y, c);
    dt::schedule_rgba (get_target (), input, low, x, y, c);
    dt::schedule_rgba (get_target (), input, high, x, y, c);
  }
};

class Combine : public Generator<Combine>
{
public:
  Input<Buffer<float, 3>> a{ "a" }, b{ "b" };
  Input<float> sign{ "sign" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c) = a (x, y, c) + sign * b (x, y, c);
    dt::interleaved_rgba (b);
    dt::schedule_rgba (get_target (), a, output, x, y, c);
  }
};

class Rotate : public Generator<Rotate>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> dx{ "dx" }, dy{ "dy" };
  Input<float> cx{ "cx" }, cy{ "cy" }, cosine{ "cosine" }, sine{ "sine" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // rotate around the center of the shape in source coordinates
    const Expr left = input.dim (0).min (), top = input.dim (1).min ();
    const Expr rx = x - dx - left - cx, ry = y - dy - top - cy;
    const Expr ix = clamp (cx + rx * cosine - ry * sine, 0.f,
                           cast<float> (input.dim (0).extent () - 1));
    const Expr iy = clamp (cy + rx * sine + ry * cosine, 0.f,
                           cast<float> (input.dim (1).extent () - 1));
    const Expr x0 = cast<int> (ix), y0 = cast<int> (iy);
    const Expr x1 = min (x0 + 1, input.dim (0).extent () - 1),
               y1 = min (y0 + 1, input.dim (1).extent () - 1);
    const Expr fx = ix - x0, fy = iy - y0;
    output (x, y, c) = input (left + x0, top + y0, c) * (1.f - fx) * (1.f - fy)
                       + input (left + x1, top + y0, c) * fx * (1.f - fy)
                       + input (left + x0, top + y1, c) * (1.f - fx) * fy
                       + input (left + x1, top + y1, c) * fx * fy;
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class Mix : public Generator<Mix>
{
public:
  Input<Buffer<float, 3>> layer{ "layer" }, patch{ "patch" }, mask{ "mask" };
  Input<float> opacity{ "opacity" };
  Input<int> display{ "display" }, fill{ "fill" };
  Input<float[3]> color{ "color" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr f = mask (x, y, 0) * opacity;
    const Expr paint = mux (c, { color[0], color[1], color[2], 0.f });
    const Expr src = select (fill != 0, paint, patch (x, y, c));
    const Expr value = (1.f - f) * layer (x, y, c) + f * src;
    output (x, y, c) = select (c == 3 && display != 0, max (f, value), value);
    mask.dim (2).set_bounds (0, 1).set_stride (1);
    dt::interleaved_rgba (patch);
    dt::schedule_rgba (get_target (), layer, output, x, y, c);
  }
};

class Gaussian : public Generator<Gaussian>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Gaussian filter;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func src;
    src (x, y, c) = input (x, y, c);
    // the stamp defines the endpoints of both recurrences
    const Func blurred = filter.blur (get_target (), output, src, 4);
    output (x, y, c) = blurred (x, y, c);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

struct Begin
{
  Expr
  running () const
  {
    return cast<bool> (true);
  }
};

struct Continue
{
  GeneratorInput<Buffer<float, 0>> previous{ "previous" };
  GeneratorInput<float> threshold{ "threshold" };

  Expr
  running () const
  {
    return !(previous () < threshold);
  }
};

// Jean-Yves Couleaud's GIMP healing method solves for the difference from
// the source. The second checkerboard color reads the updated first color
template <typename State> class Heal : public Generator<Heal<State>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" }, mask{ "mask" };
  GeneratorInput<float> weight{ "weight" };
  State state;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };
  GeneratorOutput<Buffer<float, 0>> error{ "error" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr x0 = input.dim (0).min (), x1 = input.dim (0).max ();
    const Expr y0 = input.dim (1).min (), y1 = input.dim (1).max ();
    const Expr black = ((x - x0 + y - y0) & 1) == 0;
    // a converged step has zero correction and zero residual, so it stays
    // converged
    const Expr active = state.running () && mask (x, y, 0) != 0.f;
    const Expr degree
        = 4.f - select (x == x0, 1.f, 0.f) - select (x == x1, 1.f, 0.f)
          - select (y == y0, 1.f, 0.f) - select (y == y1, 1.f, 0.f);
    const auto correction = [&] (const Func &v)
      {
        const Expr neighbors = v (x, y - 1, c) + v (x, y + 1, c)
                               + v (x - 1, y, c) + v (x + 1, y, c);
        return weight * (degree * input (x, y, c) - neighbors);
      };
    const Func src = BoundaryConditions::constant_exterior (input, 0.f);
    Func first, updated;
    first (x, y, c) = select (active && black, correction (src), 0.f);
    updated (x, y, c) = input (x, y, c) - first (x, y, c);
    const Region bounds = { { x0, input.dim (0).extent () },
                            { y0, input.dim (1).extent () },
                            { 0, 4 } };
    const Func middle
        = BoundaryConditions::constant_exterior (updated, 0.f, bounds);
    const Expr delta
        = select (active && !black, correction (middle), first (x, y, c));
    output (x, y, c) = input (x, y, c) - delta;

    // measure the actual RGB update to avoid storing a second image
    // of corrections. Alpha follows the solve without affecting convergence
    const Expr width = input.dim (0).extent ();
    RDom rx (x0, width), ry (y0, input.dim (1).extent ());
    Func residual, column;
    Expr squared = 0.f;
    for (int k = 0; k < 3; ++k)
      {
        const Expr change = input (x, y, k) - output (x, y, k);
        squared += change * change;
      }
    residual (x, y) = squared;
    column (x) = sum (residual (x, ry));

    mask.dim (2).set_bounds (0, 1).set_stride (1);
    dt::interleaved_rgba (input);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y);
    const Target device_target = this->get_target ();
    column.compute_root ();
    if (device_target.has_gpu_feature ())
      {
        Var xi, yi, block, thread;
        output.fuse (c, x, x).gpu_tile (x, y, xi, yi, 64, 2,
                                        TailStrategy::GuardWithIf);

        // when one workgroup covers all columns, keep their sums in shared
        // memory and skip the per-iteration allocation and extra launch
        constexpr int lanes = 128;
        const Expr narrow = width <= lanes;
        Func local;
        RDom lane (0, lanes);
        local (x)
            = select (x < width, sum (residual (min (x1, x0 + x), ry)), 0.f);
        error () = select (narrow, sum (local (lane)), sum (column (rx)));
        error.split (Var::outermost (), Var::outermost (), thread, 1)
            .split (Var::outermost (), Var::outermost (), block, 1)
            .gpu (block, thread);
        error.specialize (narrow);
        local.compute_at (error, block)
            .store_in (MemoryType::GPUShared)
            .gpu_threads (x);
        column.gpu_tile (x, xi, lanes, TailStrategy::GuardWithIf);
      }
    else
      {
        error () = sum (column (rx));
        const int lanes = device_target.natural_vector_size<float> ();
        Var yi;
        output.unroll (c)
            .vectorize (x, lanes, TailStrategy::GuardWithIf)
            .split (y, y, yi, 8, TailStrategy::GuardWithIf)
            .parallel (y);
        first.compute_at (output, y)
            .bound (c, 0, 4)
            .reorder (c, x, y)
            .unroll (c)
            .vectorize (x, lanes, TailStrategy::GuardWithIf);
        column.vectorize (x, lanes, TailStrategy::GuardWithIf).parallel (x);
      }
  }
};

class Stamp : public Generator<Stamp>
{
public:
  Input<Buffer<float, 3>> patch{ "patch" };
  Output<Buffer<float, 3>> layer{ "layer" };

  void
  generate ()
  {
    Var x, y, c;
    RDom r (patch.dim (0).min (), patch.dim (0).extent (),
            patch.dim (1).min (), patch.dim (1).extent ());
    // preserve the rest of the layer, including earlier repairs
    layer (x, y, c) = undef<float> ();
    layer (r.x, r.y, c) = patch (r.x, r.y, c);
    dt::interleaved_rgba (patch);
    dt::interleaved_rgba (layer);
    layer.bound (c, 0, 4);
    layer.update ().reorder (c, r.x, r.y).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        RVar xi, yi;
        // leaving the undefined initialization on the host requires a host
        // pointer
        layer.gpu_single_thread ();
        layer.update ().gpu_tile (r.x, r.y, xi, yi, 16, 16,
                                  TailStrategy::GuardWithIf);
      }
    else
      layer.update ()
          .vectorize (r.x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (r.y);
  }
};

// samples that take part in a solve
class Count : public Generator<Count>
{
public:
  Input<Buffer<float, 3>> mask{ "mask" };
  Output<Buffer<int32_t, 0>> count{ "count" };

  void
  generate ()
  {
    Var x;
    RDom rx (mask.dim (0).min (), mask.dim (0).extent ()),
        ry (mask.dim (1).min (), mask.dim (1).extent ());
    Func column;
    column (x) = sum (cast<int32_t> (mask (x, ry, 0) != 0.f));
    count () = sum (column (rx));

    mask.dim (2).set_bounds (0, 1).set_stride (1);
    column.compute_root ();
    if (get_target ().has_gpu_feature ())
      {
        Var xi;
        column.gpu_tile (x, xi, 128, TailStrategy::GuardWithIf);
        count.gpu_single_thread ();
      }
    else
      column.parallel (x);
  }
};

// show the coverage collected in the fourth lane
class Tint : public Generator<Tint>
{
public:
  Input<Buffer<float, 3>> layer{ "layer" }, alpha{ "alpha" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr f = layer (x, y, 3);
    output (x, y, c) = select (c == 3, alpha (x, y, 3),
                               (1.f - f) * layer (x, y, c)
                                   + f * mux (c, { 1.f, 1.f, 0.f, 0.f }));
    dt::interleaved_rgba (alpha);
    dt::schedule_rgba (get_target (), layer, output, x, y, c);
  }
};

class Measure : public Generator<Measure>
{
public:
  Input<Buffer<float, 3>> lab{ "lab" };
  Output<Buffer<float, 1>> levels{ "levels" };

  void
  generate ()
  {
    Var x, k;
    RDom rx (lab.dim (0).min (), lab.dim (0).extent ()),
        ry (lab.dim (1).min (), lab.dim (1).extent ());
    Func column;
    const Expr lightness = lab (x, ry, 0);
    column (x)
        = Tuple (minimum (lightness), sum (lightness), maximum (lightness));
    const Expr pixels
        = cast<float> (lab.dim (0).extent ()) * lab.dim (1).extent ();
    levels (k)
        = mux (k, { minimum (column (rx)[0]), sum (column (rx)[1]) / pixels,
                    maximum (column (rx)[2]) })
          / 100.f;

    dt::interleaved_rgba (lab);
    levels.dim (0).set_bounds (0, 3);
    levels.bound (k, 0, 3).unroll (k);
    column.compute_root ();
    if (get_target ().has_gpu_feature ())
      {
        Var xi;
        column.gpu_tile (x, xi, 128, TailStrategy::GuardWithIf);
        levels.gpu_single_thread ();
      }
    else
      column.parallel (x);
  }
};

class Levels : public Generator<Levels>
{
public:
  Input<Buffer<float, 3>> lab{ "lab" };
  Input<float> left{ "left" }, right{ "right" }, gamma{ "gamma" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr value = lab (x, y, 0) / 100.f;
    const Expr lightness
        = select (value <= left, 0.f,
                  100.f * pow ((value - left) / (right - left), gamma));
    output (x, y, c) = select (c == 0, lightness, lab (x, y, c));
    dt::schedule_rgba (get_target (), lab, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Layer, dt_retouch_layer)
HALIDE_REGISTER_GENERATOR (Wavelet, dt_retouch_wavelet)
HALIDE_REGISTER_GENERATOR (Combine, dt_retouch_combine)
HALIDE_REGISTER_GENERATOR (Rotate, dt_retouch_rotate)
HALIDE_REGISTER_GENERATOR (Mix, dt_retouch_mix)
HALIDE_REGISTER_GENERATOR (Gaussian, dt_retouch_gaussian)
HALIDE_REGISTER_GENERATOR (Heal<Begin>, dt_retouch_heal)
HALIDE_REGISTER_GENERATOR (Heal<Continue>, dt_retouch_heal_next)
HALIDE_REGISTER_GENERATOR (Stamp, dt_retouch_stamp)
HALIDE_REGISTER_GENERATOR (Count, dt_retouch_count)
HALIDE_REGISTER_GENERATOR (Tint, dt_retouch_tint)
HALIDE_REGISTER_GENERATOR (Measure, dt_retouch_measure)
HALIDE_REGISTER_GENERATOR (Levels, dt_retouch_levels)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
