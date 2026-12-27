/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "color.h"
#include "kernels/spektra_sim.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
using dt::RGB;
using dt::ops::film::SF_GRAIN_MAX_SUBLAYERS;
using dt::ops::film::SF_NLE;
using Image = Buffer<float, 3>;
using Table = Buffer<float, 1>;

template <typename Buffer>
void
_rgb (Buffer &image)
{
  image.dim (0).set_stride (3);
  image.dim (2).set_bounds (0, 3).set_stride (1);
}

template <typename Output>
void
_schedule (const Target &target, Output &output, Var x, Var y, Var c)
{
  _rgb (output);
  output.bound (c, 0, 3).reorder (c, x, y).unroll (c);
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    output
        .vectorize (x, target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}

template <typename Array>
Expr
_channel (const Array &v, Expr c)
{
  return mux (c, { v[0], v[1], v[2] });
}

template <typename Buffer>
RGB
_pixel (const Buffer &image, Expr x, Expr y)
{
  return { image (x, y, 0), image (x, y, 1), image (x, y, 2) };
}

Expr
_mix (Expr a, Expr b, Expr f)
{
  return a + f * (b - a);
}

Expr
_log_exposure (Expr v)
{
  return log (max (v, 0.f) + 1e-10f) * (1.f / logf (10.f));
}

// fractional coordinates at the upper edge belong to the final cell
struct Cell
{
  Expr i, f;

  Cell (Expr coordinate, Expr n)
  {
    const Expr v = clamp (coordinate, 0.f, cast<float> (n - 1));
    i = clamp (cast<int> (v), 0, n - 2);
    f = v - i;
  }
};

template <typename Curves>
Expr
_curve (const Curves &curves, Expr x, Expr c)
{
  const Cell cell (x, SF_NLE);
  return _mix (curves (3 * cell.i + c), curves (3 * (cell.i + 1) + c), cell.f);
}

Expr
_mitchell (Expr distance)
{
  // Mitchell-Netravali, B = C = 1/3
  const Expr x = abs (distance);
  return select (x < 1.f, (7.f * x - 12.f) * x * x + 16.f / 3.f, x < 2.f,
                 ((-7.f / 3.f * x + 12.f) * x - 20.f) * x + 32.f / 3.f, 0.f)
         / 6.f;
}

class Expose : public Generator<Expose>
{
public:
  Input<Image> input{ "input" };
  Input<Table> lut{ "lut" };
  Input<int> side{ "side" };
  Input<float[9]> matrix{ "matrix" };
  Input<float> ev{ "ev" }, start{ "start" }, end{ "end" },
      inverse{ "inverse" };
  Input<float> sharpness{ "sharpness" }, gain{ "gain" }, lift{ "lift" },
      slope{ "slope" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    dt::interleaved_rgba (input);
    const RGB xyz = dt::transform (matrix, _pixel (input, x, y));
    const Expr brightness = xyz[0] + xyz[1] + xyz[2];
    const Expr inv = 1.f / max (brightness, 1e-10f);
    const Expr u = 1.f - xyz[0] * inv;
    const Cell col (u * u * (side - 1), side);
    const Cell row (xyz[1] * inv / max (u, 1e-10f) * (side - 1), side);
    Expr sum = 0.f, norm = 0.f;
    for (int i = -1; i <= 2; i++)
      for (int j = -1; j <= 2; j++)
        {
          const Expr w = _mitchell (col.f - i) * _mitchell (row.f - j);
          const auto reflect = [&] (Expr t)
            {
              return clamp (
                  select (t < 0, -t, t >= side, 2 * (side - 1) - t, t), 0,
                  side - 1);
            };
          const Expr a = reflect (col.i + i), b = reflect (row.i + j);
          sum += w * lut (3 * (a * side + b) + c);
          norm += w;
        }
    const Expr v = max (
        sum / norm * select (is_finite (brightness), brightness, 0.f) * ev,
        0.f);
    // linear continuation avoids overflowing the exponential on HDR input
    const Expr t = sharpness * (min (v, end) - start) * inverse;
    output (x, y, c)
        = v
          + select (v <= start, 0.f, v <= end, gain * (exp (t) - t - 1.f),
                    lift + slope * (v - end));
    _schedule (get_target (), output, x, y, c);
  }
};

struct Film
{
  GeneratorInput<Image> raw{ "raw" };
  GeneratorInput<Table> curves{ "curves" };
  GeneratorInput<float> scale{ "scale" }, first{ "first" },
      inv_step{ "inv_step" };
  GeneratorInput<int> langmuir{ "langmuir" };
  GeneratorInput<float[3]> k{ "k" }, reference{ "reference" };

  Expr
  response (Expr value, Expr c) const
  {
    const Expr K = _channel (k, c);
    return select (langmuir != 0,
                   value * (K + _channel (reference, c)) / (K + value), value);
  }

  Expr
  density (Expr x, Expr y, Expr c, Expr correction) const
  {
    const Expr exposure = _log_exposure (raw (x, y, c) * scale);
    return _curve (curves, (exposure - correction - first) * inv_step, c);
  }
};

class Inhibitor : public Generator<Inhibitor>
{
public:
  Film film;
  Input<int> positive{ "positive" };
  Input<float[3]> dmax{ "dmax" };
  Input<float[9]> matrix{ "matrix" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (film.raw);
    RGB silver;
    for (int i = 0; i < 3; ++i)
      {
        const Expr density = film.density (x, y, i, 0.f);
        silver[i] = film.response (
            select (positive != 0, dmax[i] - density, density), i);
      }
    output (x, y, c) = _channel (dt::transform (matrix, silver), c);
    _schedule (get_target (), output, x, y, c);
  }
};

class Develop : public Generator<Develop>
{
public:
  Film film;
  Input<Image> correction{ "correction" };
  Input<int> active{ "active" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (film.raw);
    _rgb (correction);
    const Expr inhibition
        = select (active != 0, film.response (correction (x, y, c), c), 0.f);
    output (x, y, c) = film.density (x, y, c, inhibition);
    _schedule (get_target (), output, x, y, c);
  }
};

Expr
_hermite (Expr a, Expr b, Expr da, Expr db, Expr t)
{
  const Expr t2 = t * t, t3 = t2 * t;
  return (2.f * t3 - 3.f * t2 + 1.f) * a + (t3 - 2.f * t2 + t) * da
         + (3.f * t2 - 2.f * t3) * b + (t3 - t2) * db;
}

// both the enlarger and scanner tabulate a spectral integral in log exposure
class Spectral : public Generator<Spectral>
{
public:
  Input<Image> input{ "input" };
  Input<Table> lut{ "lut" }, sx{ "sx" }, sy{ "sy" }, sz{ "sz" };
  Input<Table> low{ "low" }, high{ "high" };
  Input<int> size{ "size" };
  Input<float[3]> base{ "base" }, inverse{ "inverse" };
  Input<float> exposure{ "exposure" };
  Input<int> print{ "print" }, linear{ "linear" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    const auto cell = [&] (int channel)
      {
        return Cell ((input (x, y, channel) - base[channel]) * inverse[channel]
                         * (size - 1),
                     size);
      };
    const Cell r = cell (0), g = cell (1), b = cell (2);
    const Expr n = size, m = n - 1;
    Expr z[2], dz[2];
    for (int k = 0; k < 2; ++k)
      {
        Expr v[2], dy[2], slope[2];
        for (int j = 0; j < 2; ++j)
          {
            const Expr i0 = ((r.i * n + g.i + j) * n + b.i + k) * 3 + c;
            const Expr i1 = i0 + n * n * 3;
            v[j] = _hermite (lut (i0), lut (i1), sx (i0), sx (i1), r.f);
            dy[j] = _mix (sy (i0), sy (i1), r.f);
            slope[j] = _mix (sz (i0), sz (i1), r.f);
          }
        z[k] = _hermite (v[0], v[1], dy[0], dy[1], g.f);
        dz[k] = _mix (slope[0], slope[1], g.f);
      }
    const Expr idx = ((r.i * m + g.i) * m + b.i) * 3 + c;
    const Expr v = clamp (_hermite (z[0], z[1], dz[0], dz[1], b.f), low (idx),
                          high (idx));
    const Expr log_value = select (print != 0, max (v + exposure, -30.f), v);
    output (x, y, c)
        = select (linear != 0, exp (log_value * logf (10.f)), log_value);
    _schedule (get_target (), output, x, y, c);
  }
};

class Print : public Generator<Print>
{
public:
  Input<Image> input{ "input" };
  Input<Table> curves{ "curves" };
  Input<float> first{ "first" }, inv_step{ "inv_step" };
  Input<int> linear{ "linear" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    const Expr v = input (x, y, c);
    const Expr exposure = select (linear != 0, _log_exposure (v), v);
    output (x, y, c) = _curve (curves, (exposure - first) * inv_step, c);
    _schedule (get_target (), output, x, y, c);
  }
};

class Convolve : public Generator<Convolve>
{
public:
  Input<Image> input{ "input" };
  Input<Table> weights{ "weights" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    const Expr taps = weights.dim (0).extent () / 3;
    RDom k (0, taps);
    const Expr col
        = clamp (y + k - taps / 2, input.dim (0).min (), input.dim (0).max ());
    // transpose so a second call filters columns with the same edge rule
    output (x, y, c) = sum (input (col, x, c) * weights (k * 3 + c));
    _schedule (get_target (), output, x, y, c);
  }
};

class Recursive : public Generator<Recursive>
{
public:
  Input<Image> input{ "input" };
  Input<float[3]> b{ "b" }, b2{ "b2" }, b3{ "b3" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    output (x, y, c) = input (y, x, c);
    const auto line = input.dim (0);
    for (int pass = 0; pass < 2; ++pass)
      {
        RDom r (0, line.extent ());
        const auto step = [&] (int distance)
          {
            const Expr i = max (0, r - distance);
            return pass == 0 ? line.min () + i : line.max () - i;
          };
        const Expr v = output (x, step (0), c), w1 = output (x, step (1), c);
        const Expr w2 = output (x, step (2), c), w3 = output (x, step (3), c);
        // Young-van Vliet in differences preserves a constant even when B is
        // tiny
        const Expr delta = _channel (b, c) * (v - w1)
                           + _channel (b2, c) * (w2 - w1)
                           + _channel (b3, c) * (w3 - w1);
        output (x, step (0), c)
            = select (_channel (b, c) == 1.f, v, strict_float (w1 + delta));
        auto scan = output.update (pass).reorder (c, r, x).unroll (c);
        if (get_target ().has_gpu_feature ())
          {
            Var xi;
            scan.gpu_tile (x, xi, 128, TailStrategy::GuardWithIf);
          }
        else
          scan.vectorize (x, get_target ().natural_vector_size<float> (),
                          TailStrategy::GuardWithIf)
              .parallel (x);
      }
    _schedule (get_target (), output, x, y, c);
  }
};

class Reduce : public Generator<Reduce>
{
public:
  Input<Image> input{ "input" };
  Input<int> block{ "block" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    const auto width = input.dim (0), height = input.dim (1);
    const Expr left = max (x * block, width.min ()),
               top = max (y * block, height.min ());
    const Expr dx = min ((x + 1) * block, width.max () + 1) - left;
    const Expr dy = min ((y + 1) * block, height.max () + 1) - top;
    RDom r (0, min (block, width.extent ()), 0, min (block, height.extent ()));
    const Expr a = clamp (left + r.x, width.min (), width.max ());
    const Expr b = clamp (top + r.y, height.min (), height.max ());
    output (x, y, c)
        = sum (select (r.x < dx && r.y < dy, input (a, b, c), 0.f))
          / (dx * dy);
    _schedule (get_target (), output, x, y, c);
  }
};

class Expand : public Generator<Expand>
{
public:
  Input<Image> input{ "input" };
  Input<int> block{ "block" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    const Func low = BoundaryConditions::repeat_edge (input);
    const Expr u = (x + .5f) / block - .5f, v = (y + .5f) / block - .5f;
    const Expr i = cast<int> (floor (u)), j = cast<int> (floor (v));
    const Expr top = _mix (low (i, j, c), low (i + 1, j, c), u - i);
    const Expr bottom = _mix (low (i, j + 1, c), low (i + 1, j + 1, c), u - i);
    output (x, y, c) = _mix (top, bottom, v - j);
    _schedule (get_target (), output, x, y, c);
  }
};

class Mix : public Generator<Mix>
{
public:
  Input<Image> a{ "a" }, b{ "b" };
  Input<float[3]> wa{ "wa" }, wb{ "wb" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (a);
    _rgb (b);
    output (x, y, c)
        = _channel (wa, c) * a (x, y, c) + _channel (wb, c) * b (x, y, c);
    _schedule (get_target (), output, x, y, c);
  }
};

Expr
_uniform (Expr seed)
{
  Expr v = (seed ^ (seed >> 16)) * Expr (0x7feb352du);
  v = (v ^ (v >> 15)) * Expr (0x846ca68bu);
  return cast<float> ((v ^ (v >> 16)) & 0xffffff) * 0x1p-24f;
}

// the Irwin-Hall draw is shared by the normal approximation and the
// exact Poisson quantile so a change in exposure preserves the pattern
Expr
_draw (Expr seed)
{
  return _uniform (seed) + _uniform (seed * Expr (2654435761u) + 1)
         + _uniform (seed * Expr (2246822519u) + 2)
         + _uniform (seed * Expr (3266489917u) + 3);
}

Expr
_seed (Expr x, Expr y, Expr layer, Expr salt)
{
  return (cast<uint32_t> (x) * 73856093) ^ (cast<uint32_t> (y) * 19349663)
         ^ (cast<uint32_t> (layer) * 83492791) ^ salt;
}

Expr
_density (const GeneratorInput<Image> &input, Expr x, Expr y, Expr c,
          Expr mono)
{
  return select (mono != 0,
                 (input (x, y, 0) + input (x, y, 1) + input (x, y, 2)) / 3.f,
                 input (x, y, c));
}

class Position : public Generator<Position>
{
public:
  Input<Image> input{ "input" };
  Input<Table> total{ "total" };
  Input<int> mono{ "mono" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    const Expr density = _density (input, x, y, c, mono);
    const Expr ch = select (mono != 0, 1, c);
    const auto at = [&] (Expr i) { return total (i * 3 + ch); };
    const Expr increasing = at (SF_NLE - 1) >= at (0);
    Expr lower = 0;
    for (int step = SF_NLE / 2; step; step /= 2)
      {
        const Expr mid = min (lower + step, SF_NLE - 2);
        lower = select (
            select (increasing, at (mid) <= density, at (mid) >= density), mid,
            lower);
      }
    const Expr delta = at (lower + 1) - at (lower);
    const Expr fraction
        = select (abs (delta) > 1e-9f, (density - at (lower)) / delta, 0.f);
    output (x, y, c) = lower + clamp (fraction, 0.f, 1.f);
    _schedule (get_target (), output, x, y, c);
  }
};

class Particle : public Generator<Particle>
{
public:
  Input<Image> position{ "position" };
  Input<Table> curves{ "curves" };
  Input<int> layer{ "layer" }, mono{ "mono" };
  Input<uint32_t> salt{ "salt" };
  Input<float[3]> floor_d{ "floor_d" }, dmax{ "dmax" }, count{ "count" },
      uniformity{ "uniformity" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (position);
    const Expr ch = select (mono != 0, 1, c);
    const Cell cell (position (x, y, c), SF_NLE);
    const auto at = [&] (Expr i)
      { return curves ((i * SF_GRAIN_MAX_SUBLAYERS + layer) * 3 + ch); };
    const Expr d
        = _mix (at (cell.i), at (cell.i + 1), cell.f) + _channel (floor_d, ch);
    const Expr maximum = _channel (dmax, ch), n = _channel (count, ch);
    const Expr p
        = clamp (select (maximum > 0.f, d / maximum, 0.f), 1e-6f, 1.f - 1e-6f);
    const Expr sat = 1.f - p * _channel (uniformity, ch) * (1.f - 1e-6f);
    const Expr lambda = n * p / sat;
    const Expr seed
        = _seed (x, y, layer * 10 + select (mono != 0, 0, c), salt);
    const Expr s = _draw (seed * Expr (0x9e3779b9u) + 1);
    const Expr normal = lambda + sqrt (lambda) * (s - 2.f) * 1.7320508f;
    const Expr a = min (s, 4.f - s), b = max (a - 1.f, 0.f);
    const Expr lo = (a * a * a * a - 4.f * b * b * b * b) / 24.f;
    const Expr u = select (s > 2.f, 1.f - lo, lo);

    // for lambda < 12 the remaining probabilities after 40 terms
    // are smaller than half an ulp of the accumulated float CDF
    RDom k (1, 40);
    k.where (lambda < 12.f);
    Func poisson;
    const Expr first = exp (-lambda);
    poisson (x, y, c) = Tuple (first, first, 0.f);
    const auto prev = poisson (x, y, c);
    const Expr probability = prev[0] * (lambda / k);
    // the count advances only if the rounded cumulative probability increases
    const Expr next = strict_float (prev[1] + probability);
    poisson (x, y, c)
        = Tuple (probability, next,
                 prev[2] + select (u > prev[1] && next > prev[1], 1.f, 0.f));
    const Expr grains = select (lambda < 12.f, poisson (x, y, c)[2], normal);
    output (x, y, c) = grains * (maximum / max (n, 1e-9f)) * sat;
    _rgb (output);
    output.bound (c, 0, 3).reorder (c, x, y).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        poisson.compute_at (output, xi);
      }
    else
      {
        output.parallel (y);
        poisson.compute_at (output, x);
      }
    poisson.unroll (c);
    poisson.update ().reorder (c, k, x, y).unroll (c);
  }
};

class Grain : public Generator<Grain>
{
public:
  Input<Image> input{ "input" }, sum{ "sum" };
  Input<int> mono{ "mono" };
  Input<float[3]> floor_d{ "floor_d" };
  Input<float> amount{ "amount" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    _rgb (sum);
    const Expr clean = _density (input, x, y, c, mono);
    const Expr grained
        = sum (x, y, c) - _channel (floor_d, select (mono != 0, 1, c));
    output (x, y, c) = input (x, y, c) + (grained - clean) * amount;
    _schedule (get_target (), output, x, y, c);
  }
};

class Recover : public Generator<Recover>
{
public:
  Input<Image> input{ "input" }, blur{ "blur" };
  Input<float[3]> floor_d{ "floor_d" };
  Input<float> amount{ "amount" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    _rgb (blur);
    const Expr floor = _channel (floor_d, c);
    const Expr d = max (input (x, y, c) + floor, 0.f);
    const Expr ratio = d / max (blur (x, y, c) + floor, 1e-6f);
    output (x, y, c) = d * pow (clamp (ratio, .25f, 4.f), amount) - floor;
    _schedule (get_target (), output, x, y, c);
  }
};

class Glare : public Generator<Glare>
{
public:
  Input<uint32_t> salt{ "salt" };
  Input<float> mean{ "mean" }, sigma{ "sigma" }, bias{ "bias" };
  Input<float[3]> illuminant{ "illuminant" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr noise = (_draw (_seed (x, y, 0x5eed, salt)) - 2.f) * 1.7320508f;
    output (x, y, c)
        = mean * exp (sigma * noise + bias) * _channel (illuminant, c);
    _schedule (get_target (), output, x, y, c);
  }
};

class Scan : public Generator<Scan>
{
public:
  Input<Image> input{ "input" }, glare{ "glare" };
  Input<float> boost{ "boost" };
  Input<int> correct{ "correct" };
  Input<float> slope{ "slope" }, intercept{ "intercept" };
  Input<int> veil{ "veil" };
  Input<float[9]> matrix{ "matrix" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    _rgb (glare);
    RGB xyz = _pixel (input, x, y);
    const Expr Y = xyz[1] * boost;
    const Expr level = clamp (slope * Y + intercept, 0.f, 1.f) / (Y + 1e-10f);
    for (int i = 0; i < 3; i++)
      xyz[i] = xyz[i] * boost * select (correct != 0, level, 1.f)
               + select (veil != 0, glare (x, y, i), 0.f);
    output (x, y, c) = _channel (dt::transform (matrix, xyz), c);
    _schedule (get_target (), output, x, y, c);
  }
};

Expr
_knee (Expr value, float threshold, float power)
{
  const Expr t = max (0.f, value - threshold) / (1.f - threshold);
  const Expr compressed = t / pow (1.f + pow (t, power), 1.f / power);
  return select (value > threshold, threshold + (1.f - threshold) * compressed,
                 value);
}

class Compress : public Generator<Compress>
{
public:
  Input<Image> input{ "input" };
  Input<Table> limit{ "limit" };
  Input<int> levels{ "levels" }, hues{ "hues" };
  Input<float[9]> rgb_to_lms{ "rgb_to_lms" }, forward{ "forward" };
  Input<float[9]> inverse{ "inverse" }, lms_to_rgb{ "lms_to_rgb" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (input);
    RGB lms = dt::transform (rgb_to_lms, _pixel (input, x, y));
    for (Expr &v : lms)
      v = select (v < 0.f, -1.f, 1.f) * pow (abs (v), 1.f / 3.f);
    const RGB lab = dt::transform (forward, lms);
    const Expr L = _knee (lab[0], .7f, 2.2f);
    const Expr chroma = sqrt (lab[1] * lab[1] + lab[2] * lab[2]);
    const Expr angle = atan2 (lab[2], lab[1]);
    const Expr h = (angle + 3.14159265f) * hues / 6.28318531f;
    const Expr i = clamp (cast<int> (floor (h)) % hues, 0, hues - 1);
    const Expr j = clamp ((i + 1) % hues, 0, hues - 1);
    const Cell l ((L - .02f) * (levels - 1) / .98f, levels);
    const auto value = [&] (Expr row)
      {
        return _mix (limit (row * hues + i), limit (row * hues + j),
                     h - floor (h));
      };
    const Expr max_c = max (_mix (value (l.i), value (l.i + 1), l.f), 1e-9f);
    const Expr compressed = _knee (chroma / max_c, 0.f, 6.f) * max_c;
    lms = dt::transform (
        inverse, { L, compressed * cos (angle), compressed * sin (angle) });
    for (Expr &v : lms)
      v = v * v * v;
    output (x, y, c) = _channel (dt::transform (lms_to_rgb, lms), c);
    _schedule (get_target (), output, x, y, c);
  }
};

class Lightness : public Generator<Lightness>
{
public:
  Input<Image> input{ "input" };
  Input<float[9]> rgb_to_lms{ "rgb_to_lms" };
  Input<float[3]> l{ "l" };
  Output<Buffer<float, 0>> value{ "value" };
  void
  generate ()
  {
    _rgb (input);
    auto v = dt::transform (rgb_to_lms, _pixel (input, 0, 0));
    Expr result = 0.f;
    for (int c = 0; c < 3; ++c)
      result += l[c] * select (v[c] < 0.f, -1.f, 1.f)
                * pow (abs (v[c]), 1.f / 3.f);
    value () = result;
  }
};
class Finish : public Generator<Finish>
{
public:
  Input<Image> input{ "input" }, rgb{ "rgb" };
  Input<float> scale{ "scale" };
  Output<Image> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    _rgb (rgb);
    output (x, y, c)
        = select (c == 3, input (x, y, 3), rgb (x, y, min (c, 2)) * scale);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Expose, dt_spektra_expose)
HALIDE_REGISTER_GENERATOR (Inhibitor, dt_spektra_inhibitor)
HALIDE_REGISTER_GENERATOR (Develop, dt_spektra_develop)
HALIDE_REGISTER_GENERATOR (Spectral, dt_spektra_spectral)
HALIDE_REGISTER_GENERATOR (Print, dt_spektra_print)
HALIDE_REGISTER_GENERATOR (Convolve, dt_spektra_convolve)
HALIDE_REGISTER_GENERATOR (Recursive, dt_spektra_recursive)
HALIDE_REGISTER_GENERATOR (Reduce, dt_spektra_reduce)
HALIDE_REGISTER_GENERATOR (Expand, dt_spektra_expand)
HALIDE_REGISTER_GENERATOR (Mix, dt_spektra_mix)
HALIDE_REGISTER_GENERATOR (Position, dt_spektra_position)
HALIDE_REGISTER_GENERATOR (Particle, dt_spektra_particle)
HALIDE_REGISTER_GENERATOR (Grain, dt_spektra_grain)
HALIDE_REGISTER_GENERATOR (Recover, dt_spektra_recover)
HALIDE_REGISTER_GENERATOR (Glare, dt_spektra_glare)
HALIDE_REGISTER_GENERATOR (Scan, dt_spektra_scan)
HALIDE_REGISTER_GENERATOR (Compress, dt_spektra_compress)
HALIDE_REGISTER_GENERATOR (Lightness, dt_spektra_lightness)
HALIDE_REGISTER_GENERATOR (Finish, dt_spektra_finish)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
