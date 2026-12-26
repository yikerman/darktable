/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    AMaZE (Aliasing Minimization and Zipper Elimination) from RawTherapee
    Copyright (C) 2008-2010 Emil Martinec <ejmartin@uchicago.edu>
    Optimizations by Ingo Weyrich, incorporating ideas of Luis Sanz
    Rodrigues and Paul Lee.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

constexpr int block = 128, halo = 16, side = block + 2 * halo;
constexpr float eps = 1e-5f, epssq = 1e-10f;

static Expr
_square (Expr a)
{
  return a * a;
}

static Expr
_variance (Expr a, Expr b, Expr c)
{
  return 3.f * (_square (a) + _square (b) + _square (c)) - _square (a + b + c);
}

static Expr
_ratio (Expr center, Expr near, Expr far)
{
  const Expr ratio = 2.f * near / (eps + center + far);
  return select (abs (1.f - ratio) < .75f, center * ratio,
                 near + .5f * (center - far));
}

static Expr
_limit (Expr value, Expr ref, Expr a, Expr b, Expr clip)
{
  const Expr bounded = clamp (value, min (a, b), max (a, b));
  const Expr weight = 2.f * (ref - value) / (eps + value + ref);
  const Expr result = select (value >= ref, value, 2.f * value < ref, bounded,
                              weight * value + (1.f - weight) * bounded);
  return select (result > clip, clamp (result, min (a, b), max (a, b)),
                 result);
}

template <typename F>
static Expr
_cross (F f, int r)
{
  return f (0, -r) + f (-r, 0) + f (r, 0) + f (0, r);
}

template <typename F>
static Expr
_diagonal (F f, int r)
{
  return f (-r, -r) + f (r, -r) + f (-r, r) + f (r, r);
}

template <typename F>
static Expr
_off_axis (F f)
{
  return f (-1, -2) + f (1, -2) + f (-2, -1) + f (2, -1) + f (-2, 1) + f (2, 1)
         + f (-1, 2) + f (1, 2);
}

template <typename F>
static Expr
_quincunx (F f, float a, float b, float c, float d)
{
  return a * f (0, 0) + b * _diagonal (f, 1) + c * _cross (f, 2)
         + d * _diagonal (f, 2);
}

struct Direction
{
  Expr value, alternate, fluctuation, alternate_fluctuation;
};

class Amaze : public Generator<Amaze>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<uint32_t> filters{ "filters" };
  Input<float> clip{ "clip" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    // the variance and direction scans restart in each block's halo
    Var x, y, i, j, c;
    const Expr sx = block * i + x - halo;
    const Expr sy = block * j + y - halo;
    const Expr left = input.dim (0).min (), top = input.dim (1).min ();
    const Expr right = input.dim (0).max (), bottom = input.dim (1).max ();
    const Func src = BoundaryConditions::mirror_interior (
        BoundaryConditions::repeat_edge (input),
        { { left, max (2, input.dim (0).extent ()) },
          { top, max (2, input.dim (1).extent ()) } });
    Func raw, margin, color;
    // the top and left corner patches start one halo farther into the sensor
    const Expr mx
        = select (sx < left && (sy < top || sy > bottom), sx - halo, sx);
    const Expr my
        = select (sy < top && (sx < left || sx > right), sy - halo, sy);
    raw (x, y, i, j) = src (mx, my, 0);
    margin (x, y, i, j) = min (x, y, side - 1 - x, side - 1 - y,
                               right + halo - sx, bottom + halo - sy);
    color (x, y, i, j) = dt::bayer_color (sx, sy, filters);
    const Expr green = (color (x, y, i, j) & 1) != 0;
    const Expr center = raw (x, y, i, j);
    const auto sample
        = [&] (int dx, int dy) { return raw (x + dx, y + dy, i, j); };

    Func gradient, energy, estimate;
    const Expr dh = abs (sample (1, 0) - sample (-1, 0));
    const Expr dv = abs (sample (0, 1) - sample (0, -1));
    gradient (x, y, i, j) = Tuple (eps + abs (sample (2, 0) - center)
                                       + abs (center - sample (-2, 0)) + dh,
                                   eps + abs (sample (0, 2) - center)
                                       + abs (center - sample (0, -2)) + dv);
    energy (x, y, i, j) = _square (dh) + _square (dv);

    const auto axis_weight = [&] (int axis)
      {
        const int dx = 1 - axis, dy = axis;
        const Expr a = gradient (x - dx, y - dy, i, j)[axis],
                   b = gradient (x + dx, y + dy, i, j)[axis];
        return a / (a + b);
      };
    const auto cardinal = [&] (int axis)
      {
        const int dx = 1 - axis, dy = axis;
        const Expr g = gradient (x, y, i, j)[axis];
        const auto pair = [&] (int step)
          {
            const Expr a = sample (step * dx, step * dy),
                       b = sample (2 * step * dx, 2 * step * dy);
            const Expr h
                = gradient (x + 2 * step * dx, y + 2 * step * dy, i, j)[axis];
            const Expr ratio
                = a * (h + g) / (h * (eps + center) + g * (eps + b));
            const Expr ha = a + .5f * (center - b);
            return Tuple (
                select (abs (1.f - ratio) < .75f, center * ratio, ha), ha);
          };
        const Tuple a = pair (-1), b = pair (1);
        const Expr w = axis_weight (axis);
        return Direction{ w * b[0] + (1.f - w) * a[0],
                          w * b[1] + (1.f - w) * a[1], _square (a[0] - b[0]),
                          _square (a[1] - b[1]) };
      };
    const Direction along_x = cardinal (0), along_y = cardinal (1);
    const Expr clipped
        = max (center, along_x.alternate, along_y.alternate) > .8f * clip;
    const Expr sign = select (green, -1.f, 1.f);
    const auto adaptive = [&] (const Direction &d)
      { return sign * (select (clipped, d.alternate, d.value) - center); };
    const auto fluctuation = [&] (const Direction &d)
      {
        return select (clipped, d.alternate_fluctuation,
                       min (d.fluctuation, d.alternate_fluctuation));
      };
    const Tuple candidates (adaptive (along_x), adaptive (along_y),
                            sign * (along_x.alternate - center),
                            sign * (along_y.alternate - center),
                            fluctuation (along_x), fluctuation (along_y));
    estimate (x, y, i, j) = select (margin (x, y, i, j) >= 4, candidates,
                                    Tuple (0.f, 0.f, 0.f, 0.f, 0.f, 0.f));

    // each scan compares against the already bounded difference two samples
    // back
    Func difference[2];
    RDom pos (4, side - 8);
    for (int axis = 0; axis < 2; axis++)
      {
        Func &scan = difference[axis];
        const int dx = 1 - axis, dy = axis;
        const Expr u = axis ? Expr (x) : Expr (pos),
                   v = axis ? Expr (pos) : Expr (y);
        scan (x, y, i, j) = 0.f;
        const Expr previous
            = axis ? scan (x, pos - 2, i, j) : scan (pos - 2, y, i, j);
        const auto candidate = [&] (int step, int k)
          { return estimate (u + step * dx, v + step * dy, i, j)[axis + k]; };
        const Expr primary
            = _variance (previous, candidate (0, 0), candidate (2, 0));
        const Expr alternate = _variance (candidate (-2, 2), candidate (0, 2),
                                          candidate (2, 2));
        const Expr chosen
            = select (alternate < primary, candidate (0, 2), candidate (0, 0));
        const Expr s = select ((color (u, v, i, j) & 1) != 0, -1.f, 1.f);
        const Expr delta = s * chosen, ref = raw (u, v, i, j),
                   value = ref + delta;
        const Expr lo = raw (u - dx, v - dy, i, j),
                   hi = raw (u + dx, v + dy, i, j);
        const Expr bounded
            = s * (clamp (value, min (lo, hi), max (lo, hi)) - ref);
        const Expr f = 1.f + 3.f * delta / (eps + value + ref);
        const Expr result = select (value > clip, bounded, delta >= 0.f,
                                    chosen, 3.f * delta < -(value + ref),
                                    bounded, f * chosen + (1.f - f) * bounded);
        scan (u, v, i, j) = select (margin (u, v, i, j) >= 4, result, 0.f);
      }

    // compare the directional variances with fluctuations of opposing
    // estimates
    const auto cost = [&] (int axis)
      {
        const int dx = 1 - axis, dy = axis;
        const auto diff = [&] (int step)
          { return difference[axis](x + step * dx, y + step * dy, i, j); };
        const auto fluct = [&] (int step)
          { return estimate (x + step * dx, y + step * dy, i, j)[axis + 4]; };
        const auto variance = [&] (int step)
          {
            const Expr a = diff (0), b = diff (step), d = diff (2 * step),
                       e = diff (3 * step);
            const Expr sum = a + b + d + e;
            return _square (a - sum) + _square (b - sum) + _square (d - sum)
                   + _square (e - sum);
          };
        const auto changes = [&] (int step)
          { return fluct (0) + fluct (step) + fluct (2 * step); };
        const Expr w = axis_weight (axis);
        return Tuple (epssq + w * variance (1) + (1.f - w) * variance (-1),
                      epssq + w * changes (1) + (1.f - w) * changes (-1));
      };
    const Tuple hc = cost (0), vc = cost (1);
    const Expr varwt = hc[0] / (hc[0] + vc[0]),
               diffwt = hc[1] / (hc[1] + vc[1]);
    const Expr agree = (.5f - varwt) * (.5f - diffwt) > 0.f;
    const Expr direction = select (
        agree && abs (.5f - diffwt) < abs (.5f - varwt), varwt, diffwt);

    Func disparity, vote, nyquist;
    const Expr horizontal = difference[0](x, y, i, j),
               vertical = difference[1](x, y, i, j);
    disparity (x, y, i, j) = _square (vertical - horizontal);
    const auto cd
        = [&] (int a, int b) { return disparity (x + a, y + b, i, j); };
    const auto grad
        = [&] (int a, int b) { return energy (x + a, y + b, i, j); };
    const Expr texture = _quincunx (cd, .1465972771f, .1035927134f,
                                    .0732036125f, .0365543548f);
    const Expr contrast
        = .0738441189f * grad (0, 0) + .0620751197f * _cross (grad, 1)
          + .0521818195f * _diagonal (grad, 1)
          + .0368741929f * _cross (grad, 2) + .0309973220f * _off_axis (grad)
          + .0184131942f * _diagonal (grad, 2);
    vote (x, y, i, j)
        = select (margin (x, y, i, j) >= 6 && texture > .5f * contrast, 1, 0);
    const auto voted
        = [&] (int a, int b) { return vote (x + a, y + b, i, j); };
    const Expr votes = _cross (voted, 2) + _diagonal (voted, 1) + voted (0, 0);
    nyquist (x, y, i, j)
        = select (!green && margin (x, y, i, j) >= 8 && votes >= 5, 1, 0);

    // the 7x7 same-color window is separable, including the Nyquist support
    // mask
    Func moments, rows, hv;
    const Expr flagged = nyquist (x, y, i, j) != 0;
    const auto masked = [&] (Expr v) { return select (flagged, v, 0.f); };
    const Expr l = sample (-1, 0), r = sample (1, 0), u = sample (0, -1),
               d = sample (0, 1);
    moments (x, y, i, j)
        = Tuple (masked (1.f), masked (center), masked (l + r), masked (u + d),
                 masked (_square (center - l) + _square (center - r)),
                 masked (_square (center - u) + _square (center - d)));
    const auto area = [&] (Func values, int dx, int dy)
      {
        std::vector<Expr> sums (6, 0.f);
        for (int k = -6; k <= 6; k += 2)
          for (int m = 0; m < 6; m++)
            sums[m] += values (x + k * dx, y + k * dy, i, j)[m];
        return Tuple (sums);
      };
    rows (x, y, i, j) = area (moments, 1, 0);
    const Tuple total = area (rows, 0, 1);
    const auto area_var = [&] (int axis)
      {
        const Expr sum = total[1] - .5f * total[axis + 2];
        return epssq + abs (.5f * total[0] * total[axis + 4] - _square (sum));
      };
    const Expr hx = area_var (0), hy = area_var (1);
    hv (x, y, i, j) = select (flagged, hx / (hx + hy), direction);

    // an updated row contributes to the diagonal average in the next row
    const Target device_target = get_target ();
    const auto refine = [&] (Func field, int border)
      {
        Func result;
        result (x, y, i, j) = field (x, y, i, j);
        RDom p (border, side - 2 * border, border, side - 2 * border);
        const Expr here = field (p.x, p.y, i, j);
        const Expr alt = .25f
                         * (result (p.x - 1, p.y - 1, i, j)
                            + result (p.x + 1, p.y - 1, i, j)
                            + field (p.x - 1, p.y + 1, i, j)
                            + field (p.x + 1, p.y + 1, i, j));
        result (p.x, p.y, i, j)
            = select (margin (p.x, p.y, i, j) >= border
                          && abs (.5f - here) < abs (.5f - alt),
                      alt, here);
        if (device_target.has_gpu_feature ())
          result.update ().gpu_blocks (i, j);
        else
          {
            // the columns are independent since the recurrence reads only the
            // previous row
            result.update ().allow_race_conditions ().vectorize (
                p.x, device_target.natural_vector_size<float> (),
                TailStrategy::GuardWithIf);
          }
        return result;
      };
    const Func hvwt = refine (hv, 8);
    const Expr w = hvwt (x, y, i, j);
    const Expr delta = horizontal + (vertical - horizontal) * w;
    const Expr g = center + delta;
    Func curvature, corrected;
    curvature (x, y, i, j) = Tuple (masked (_square (g - .5f * (l + r))),
                                    masked (_square (g - .5f * (u + d))));
    const auto local = [&] (int axis)
      {
        const auto value = [&] (int a, int b)
          { return curvature (x + a, y + b, i, j)[axis]; };
        return epssq
               + _quincunx (value, .169917f, .108947f, .069855f, .0287182f);
      };
    const Expr gx = local (0), gy = local (1);
    corrected (x, y, i, j) = select (
        flagged, (horizontal * gy + vertical * gx) / (gx + gy), delta);

    // infer the missing red or blue along each diagonal using the green
    // variance
    Func diagonal, pm, rb;
    const auto oblique = [&] (int dy)
      {
        const auto read = [&] (int k) { return sample (k, k * dy); };
        const auto slope
            = [&] (int k) { return abs (read (k + 1) - read (k - 1)); };
        const Expr a = eps + slope (0) + slope (-1) + slope (-2),
                   b = eps + slope (0) + slope (1) + slope (2);
        const Expr value = (b * _ratio (center, read (-1), read (-2))
                            + a * _ratio (center, read (1), read (2)))
                           / (a + b);
        const auto variance = [&] (int dx, int y0)
          {
            const Expr z = sample (dx, y0);
            return _square (z - sample (dx - 1, y0 - dy))
                   + _square (z - sample (dx + 1, y0 + dy));
          };
        const Expr var = epssq + .1371949444f * _cross (variance, 1)
                         + .0564025278f * _off_axis (variance);
        return Tuple (_limit (value, center, read (-1), read (1), clip), var);
      };
    const Tuple minus = oblique (1), plus = oblique (-1);
    diagonal (x, y, i, j)
        = Tuple (minus[0], plus[0], minus[1] / (minus[1] + plus[1]));
    pm (x, y, i, j) = diagonal (x, y, i, j)[2];
    const Func pmwt = refine (pm, 10);
    const Expr t = pmwt (x, y, i, j);
    rb (x, y, i, j) = .5f
                      * (center + diagonal (x, y, i, j)[0] * (1.f - t)
                         + diagonal (x, y, i, j)[1] * t);

    // a stronger diagonal supports a second green estimate from the mean of
    // red and blue
    const auto interpolate = [&] (int axis)
      {
        const int dx = 1 - axis, dy = axis;
        const Expr a = sample (-dx, -dy), b = sample (dx, dy),
                   ref = rb (x, y, i, j);
        const Expr wa = gradient (x - dx, y - dy, i, j)[axis],
                   wb = gradient (x + dx, y + dy, i, j)[axis];
        const Expr value
            = (wa * _ratio (ref, b, rb (x + 2 * dx, y + 2 * dy, i, j))
               + wb * _ratio (ref, a, rb (x - 2 * dx, y - 2 * dy, i, j)))
              / (wa + wb);
        return _limit (value, ref, a, b, clip);
      };
    const Expr diagonal_green
        = interpolate (0) * (1.f - w) + interpolate (1) * w;
    Func chroma, channels;
    chroma (x, y, i, j)
        = select (abs (.5f - t) < abs (.5f - w), corrected (x, y, i, j),
                  diagonal_green - center);

    // the two southern weights cross their outer taps in the AMaZE
    // interpolator
    const auto diff
        = [&] (int a, int b) { return chroma (x + a, y + b, i, j); };
    Expr sum = 0.f, norm = 0.f;
    for (int dy : { -1, 1 })
      for (int dx : { -1, 1 })
        {
          const Expr a = diff (dx, dy), b = diff (-dx, -dy),
                     far = diff (3 * dx, 3 * dy);
          const Expr other = dy == 1 ? diff (-3 * dx, 3 * dy) : far;
          const Expr weight
              = 1.f / (eps + abs (a - b) + abs (a - other) + abs (b - far));
          const Expr z = 1.325f * a - .175f * far - .075f * diff (3 * dx, dy)
                         - .075f * diff (dx, dy + 2 * dx);
          sum += weight * z;
          norm += weight;
        }
    const Expr red = color (x, y, i, j) == 0;
    const Expr same = diff (0, 0), opposite = sum / norm;
    channels (x, y, i, j)
        = Tuple (select (red, same, opposite), select (red, opposite, same));

    const Expr north = hvwt (x, y - 1, i, j), south = hvwt (x, y + 1, i, j);
    const Expr east = hvwt (x + 1, y, i, j), west = hvwt (x - 1, y, i, j);
    // the weights are positive, but 2 - east - west plus the others can round
    // to zero. strict_float keeps Halide from writing the sum that way
    const Expr scale
        = 1.f / strict_float (north + (1.f - east) + (1.f - west) + south);
    const Expr final_green = select (green, center, center + same);
    const auto channel = [&] (int k)
      {
        const auto v
            = [&] (int a, int b) { return channels (x + a, y + b, i, j)[k]; };
        const Expr at_green = (north * v (0, -1) + (1.f - east) * v (1, 0)
                               + (1.f - west) * v (-1, 0) + south * v (0, 1))
                              * scale;
        return final_green - select (green, at_green, v (0, 0));
      };
    Func rgb;
    rgb (x, y, i, j) = Tuple (channel (0), final_green, channel (1));
    const auto pixel
        = rgb (x % block + halo, y % block + halo, x / block, y / block);
    const Expr value = mux (c, { pixel[0], pixel[1], pixel[2], 1.f });
    output (x, y, c) = select (is_nan (value), .5f, is_inf (value),
                               clamp (value, 0.f, 1.f), value);

    input.dim (2).set_bounds (0, 1).set_stride (1);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    const std::vector<Func> planes
        = { raw,           gradient,  energy, estimate,  difference[0],
            difference[1], disparity, vote,   nyquist,   moments,
            rows,          hv,        hvwt,   curvature, corrected,
            diagonal,      pmwt,      rb,     chroma,    channels };
    Var xi, yi;
    if (device_target.has_gpu_feature ())
      {
        // only two block rows and any partial end blocks need to be resident
        Var band, tiles, ti;
        output.split (y, band, y, 2 * block, TailStrategy::GuardWithIf)
            .gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        for (Func f : planes)
          f.compute_at (output, band)
              .fuse (i, j, tiles)
              .gpu_tile (x, y, tiles, xi, yi, ti, 16, 16, 1,
                         TailStrategy::GuardWithIf);
        difference[0].update ().gpu_blocks (i, j).gpu_threads (y);
        difference[1].update ().gpu_blocks (i, j).gpu_threads (x);
      }
    else
      {
        const int lanes = device_target.natural_vector_size<float> ();
        output.tile (x, y, xi, yi, block, block, TailStrategy::GuardWithIf)
            .vectorize (xi, lanes, TailStrategy::GuardWithIf)
            .parallel (y);
        for (Func f : planes)
          f.compute_at (output, x).vectorize (x, lanes,
                                              TailStrategy::GuardWithIf);
        difference[0]
            .update ()
            .reorder (y, pos, i, j)
            .vectorize (y, lanes, TailStrategy::GuardWithIf);
        difference[1]
            .update ()
            .reorder (x, pos, i, j)
            .vectorize (x, lanes, TailStrategy::GuardWithIf);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (Amaze, dt_demosaic_amaze)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
