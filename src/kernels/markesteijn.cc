/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    Frank Markesteijn's algorithm for Fuji X-Trans sensors, adapted from
   dcraw 9.20.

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

static Estimate
_solitary (Func raw, Func green, Expr x, Expr y, Expr d, Expr near_red, int dx,
           int dy)
{
  Expr value[2], cost = 0.f;
  for (int i = 0; i < 2; i++)
    {
      const int u = (i + 1) * dx, v = (i + 1) * dy;
      const Expr a = green (x + u, y + v, d), b = green (x - u, y - v, d);
      const Expr p = raw (x + u, y + v), q = raw (x - u, y - v);
      const Expr diff = 2.f * raw (x, y) - a - b;
      value[i] = .5f * (diff + p + q);
      const Expr delta = a - b - p + q;
      cost = fma (delta, delta, fma (diff, diff, cost));
    }
  return { select (near_red, value[0], value[1]),
           select (near_red, value[1], value[0]), cost };
}

static dt::RGB
_ypbpr (Expr red, Expr green, Expr blue)
{
  const Expr luma = fma (.2627f, red, fma (.6780f, green, .0593f * blue));
  return { luma, (blue - luma) * .56433f, (red - luma) * .67815f };
}

static dt::RGB
_ypbpr (Func rgb, Expr x, Expr y, Expr d)
{
  return _ypbpr (rgb (x, y, d)[0], rgb (x, y, d)[1], rgb (x, y, d)[2]);
}

// real envelopes of the FDC filters C2, C5, C7 and C10, even in both axes
constexpr float filters[4][7][7] = {
  {
      { 4.7656750e-02f, 3.1742360e-02f, 1.4440373e-02f, 7.7064860e-03f,
        4.6206175e-03f, 2.8622256e-03f, 8.6254580e-04f },
      { 3.9069390e-02f, 2.7841531e-02f, 1.3564070e-02f, 6.7300960e-03f,
        3.9666678e-03f, 2.2912108e-03f, 7.9726630e-04f },
      { 2.5047950e-02f, 1.9595339e-02f, 1.0998096e-02f, 5.0238560e-03f,
        2.5746695e-03f, 1.3631796e-03f, 9.1989830e-04f },
      { 1.3914310e-02f, 1.2012568e-02f, 8.1807117e-03f, 3.6997920e-03f,
        1.4510220e-03f, 1.0830342e-03f, 1.0176600e-03f },
      { 7.0748950e-03f, 6.4775435e-03f, 4.9196259e-03f, 2.6683350e-03f,
        1.3747553e-03f, 1.6974284e-03f, 1.4570230e-03f },
      { 3.2739710e-03f, 3.1386400e-03f, 2.4517318e-03f, 1.8765840e-03f,
        1.5849396e-03f, 2.1407676e-03f, 1.9808150e-03f },
      { 1.2251830e-03f, 1.1517374e-03f, 9.7743322e-04f, 1.1572160e-03f,
        1.2557114e-03f, 1.4183672e-03f, 1.3263430e-03f },
  },
  {
      { 3.5526100e-02f, 2.8353346e-02f, 1.7298522e-02f, 9.7252610e-03f,
        6.1154397e-03f, 4.3882523e-03f, 2.7792860e-03f },
      { 2.8357437e-02f, 2.3508860e-02f, 1.5224410e-02f, 8.8977370e-03f,
        5.5966947e-03f, 3.9427880e-03f, 2.5825756e-03f },
      { 1.7685751e-02f, 1.5564180e-02f, 1.0873780e-02f, 6.5899096e-03f,
        4.3062740e-03f, 2.9565622e-03f, 1.9932857e-03f },
      { 1.0705180e-02f, 9.7960485e-03f, 6.9933758e-03f, 3.9524160e-03f,
        2.8948956e-03f, 2.1495859e-03f, 1.4835260e-03f },
      { 7.0929537e-03f, 6.5930847e-03f, 4.9333620e-03f, 2.9661646e-03f,
        2.3607290e-03f, 1.7147960e-03f, 1.1767750e-03f },
      { 4.7883466e-03f, 4.3798250e-03f, 3.0828680e-03f, 1.8247605e-03f,
        1.5365880e-03f, 1.2949712e-03f, 1.1177708e-03f },
      { 2.7306350e-03f, 2.5663748e-03f, 1.7984982e-03f, 1.1587550e-03f,
        1.1979361e-03f, 1.1851949e-03f, 9.1291200e-04f },
  },
  {
      { 3.6720760e-02f, 2.9295238e-02f, 1.8421157e-02f, 1.1197760e-02f,
        7.5018181e-03f, 5.1964525e-03f, 3.0395740e-03f },
      { 2.9022565e-02f, 2.4153330e-02f, 1.6124378e-02f, 1.0172806e-02f,
        6.9157750e-03f, 4.6825256e-03f, 2.8293097e-03f },
      { 1.7411590e-02f, 1.5382356e-02f, 1.1051980e-02f, 7.1155952e-03f,
        5.0152420e-03f, 3.2151200e-03f, 1.9796013e-03f },
      { 9.4127910e-03f, 8.6071907e-03f, 6.3345140e-03f, 3.8335070e-03f,
        2.9917993e-03f, 1.9201631e-03f, 1.2264820e-03f },
      { 5.5203036e-03f, 4.9215490e-03f, 3.7657951e-03f, 2.7567988e-03f,
        2.4452800e-03f, 1.6605438e-03f, 1.1447745e-03f },
      { 3.6655613e-03f, 3.2109426e-03f, 2.4467850e-03f, 1.9442281e-03f,
        1.7388623e-03f, 1.3828940e-03f, 1.1232672e-03f },
      { 2.0804860e-03f, 1.9692068e-03f, 1.5265418e-03f, 1.2498900e-03f,
        1.2023006e-03f, 1.0730138e-03f, 8.2280910e-04f },
  },
  {
      { 4.7974810e-02f, 3.9347720e-02f, 2.5208390e-02f, 1.4189080e-02f,
        7.2893700e-03f, 3.5458860e-03f, 1.4003830e-03f },
      { 3.1972019e-02f, 2.8023390e-02f, 1.9684747e-02f, 1.2103468e-02f,
        6.6653416e-03f, 3.4961135e-03f, 1.4699789e-03f },
      { 1.4576421e-02f, 1.3674414e-02f, 1.1054734e-02f, 8.0914301e-03f,
        4.8428141e-03f, 2.5372281e-03f, 1.1513891e-03f },
      { 7.6005460e-03f, 6.6532200e-03f, 4.9548670e-03f, 3.6351670e-03f,
        2.6140190e-03f, 1.9871080e-03f, 1.2802600e-03f },
      { 4.5953260e-03f, 3.8962393e-03f, 2.3308659e-03f, 1.2374279e-03f,
        1.3411177e-03f, 1.7922350e-03f, 1.4324510e-03f },
      { 2.8653904e-03f, 2.2503798e-03f, 1.1816766e-03f, 8.0512119e-04f,
        1.4372546e-03f, 2.0508229e-03f, 1.4813769e-03f },
      { 4.8821000e-04f, 4.8639270e-04f, 7.6093720e-04f, 8.2153060e-04f,
        1.2466970e-03f, 1.7734980e-03f, 1.2212010e-03f },
  },
};

static Expr
_cross_median (Func f, Expr x, Expr y, int channel)
{
  const Expr a = f (x - 1, y)[channel], b = f (x + 1, y)[channel];
  const Expr c = f (x, y - 1)[channel], d = f (x, y + 1)[channel];
  const Expr u = max (min (a, b), min (c, d)),
             v = min (max (a, b), max (c, d));
  return clamp (f (x, y)[channel], min (u, v), max (u, v));
}

struct Xtrans
{
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  GeneratorInput<int> sgx{ "sgx" }, sgy{ "sgy" };

  Expr
  mirror (Expr x, Expr y) const
  {
    // reflecting a sensor coordinate may change its color
    const auto fold = [&] (Expr i, int axis)
      {
        const Expr a = input.dim (axis).min (), b = input.dim (axis).max ();
        return clamp (min (max (i, 2 * a - i), 2 * b - i), a, b);
      };
    const Expr u = fold (x, 0), v = fold (y, 1);
    const Expr color = sensor.color (x, y);
    Expr sum = 0.f, count = 0.f;
    for (int j = -1; j <= 1; j++)
      for (int i = -1; i <= 1; i++)
        {
          const Expr p = fold (x + i, 0), q = fold (y + j, 1);
          const Expr same = sensor.color (p, q) == color;
          sum += select (same, input (p, q, 0), 0.f);
          count += select (same, 1.f, 0.f);
        }
    const Expr reciprocal
        = mux (cast<int> (count), { 0.f, 1.f, .5f, 1.f / 3, .25f, .2f, 1.f / 6,
                                    1.f / 7, .125f, 1.f / 9 });
    return select (likely (sensor.color (u, v) == color), input (u, v, 0),
                   strict_float (sum * reciprocal));
  }

  dt::RGB
  frequency_chroma (Var x, Var y, Var d, Func raw, Expr direction,
                    dt::RGB mean, Expr pure, std::vector<Func> &planes,
                    std::vector<Func> &directional) const
  {
    // the phase of each complex tap combines with the output modulation at the
    // sample only the real part survives, given by cos(2*pi*n/3) and
    // alternating signs
    const auto phase = [] (Expr n) { return select (n % 3 == 0, 1.f, -.5f); };
    const Expr dx = x - sgx, dy = y - sgy;
    const Expr red_right = sensor.color (sgx + 1, sgy) == 0;
    const Expr sign = select (((dx + dy) % 2 == 0) == red_right, -1.f, 1.f);
    const Expr p = raw (x, y);
    Func carrier, filtered, chroma;
    carrier (x, y, d) = p
                        * mux (d, { sign * phase (dx), -phase (dx + dy),
                                    phase (dy - dx), sign * phase (dy) });

    Expr sum = 0.f;
    for (int j = 0; j <= 6; j++)
      for (int i = 0; i <= 6; i++)
        {
          Expr samples = carrier (x + i, y + j, d);
          if (i)
            samples += carrier (x - i, y + j, d);
          if (j)
            samples += carrier (x + i, y - j, d);
          if (i && j)
            samples += carrier (x - i, y - j, d);
          const Expr tap = mux (d, { filters[0][j][i], filters[1][j][i],
                                     filters[2][j][i], filters[3][j][i] });
          sum = fma (tap, samples, sum);
        }
    filtered (x, y, d) = sum;
    directional.insert (directional.end (), { carrier, filtered });

    // the common luminance term of the inverse matrix cancels in Pb and Pr
    const Expr a = 1.5f * filtered (x, y, 1) - filtered (x, y, 2);
    const Expr b = 3.f
                   * (direction * filtered (x, y, 3)
                      - (1.f - direction) * filtered (x, y, 0));
    const auto fdc = _ypbpr (a + b, -.8f * a, a - b);
    chroma (x, y) = Tuple (fdc[1], fdc[2]);
    planes.push_back (chroma);

    const auto m = _ypbpr (mean[0], mean[1], mean[2]);
    const Expr u = _cross_median (chroma, x, y, 0),
               v = _cross_median (chroma, x, y, 1);
    const Expr pb = select (
        pure != 0 || (abs (u) < abs (m[1]) && abs (v) < 1.02f * abs (m[2])), u,
        m[1]);
    const Expr pr = select (
        pure != 0 || (abs (v) < abs (m[2]) && abs (u) < 1.02f * abs (m[2])), v,
        m[2]);
    return { m[0] + 1.474600014746f * pr,
             m[0] - .15498578286403f * pb - .571353132557189f * pr,
             m[0] + 1.77201282937288f * pb };
  }

  void
  reconstruct (const Target &device_target,
               GeneratorOutput<Buffer<float, 3>> &output, bool refine,
               Expr pure = {})
  {
    const bool fdc = pure.defined ();
    Var x, y, d, c;
    Func raw, color, edge, limits;
    const Func src = BoundaryConditions::repeat_edge (input);
    raw (x, y) = fdc ? mirror (x, y) : max (0.f, src (x, y, 0));
    color (x, y) = sensor.color (x, y);
    edge (x, y) = min (x - input.dim (0).min (), input.dim (0).max () - x,
                       y - input.dim (1).min (), input.dim (1).max () - y);

    // each 3x3 cell has a solitary green center, red or blue sides and green
    // corners
    const Expr px = (x - sgx + 1) % 3 - 1, py = (y - sgy + 1) % 3 - 1;
    const Expr side = color (x, y) != 1;
    const Expr corner = px != 0 && py != 0;
    const Expr red = color (x, y) == 0;
    const Expr center = raw (x, y);
    const auto along = [&] (int i) { return raw (x + i * px, y + i * py); };
    const auto across = [&] (int i) { return raw (x + i * py, y - i * px); };
    const Expr diag1 = raw (x + px + py, y + py - px),
               diag2 = raw (x + px - py, y + py + px);
    const Expr lo
        = min (across (1), across (-1), along (2), along (-1), diag1, diag2);
    const Expr hi
        = max (across (1), across (-1), along (2), along (-1), diag1, diag2);
    limits (x, y) = Tuple (lo, max (hi, 0.f));

    // a pair shares six green samples. The four planes follow x, y and the two
    // diagonals
    const Expr transverse = d == select (py == 0, 1, 0);
    const Expr qx = select (d < 2, -px, d == 2, px + py, px - py);
    const Expr qy = select (d < 2, -py, d == 2, py + px, py - px);
    const auto diagonal = [&] (int i) { return raw (x + i * qx, y + i * qy); };
    const Expr perpendicular = fma (.6796875f, across (1) + across (-1),
                                    -.1796875f * (across (2) + across (-2)));
    const Expr axial
        = fma (.87109375f, along (-1),
               fma (.13f, along (2), .359375f * (center - along (-2))));
    const Expr oblique = fma (
        .640625f, diagonal (1),
        fma (.359375f, diagonal (-2),
             .12890625f * (2.f * center - diagonal (3) - diagonal (-3))));
    const Expr estimate
        = select (transverse, perpendicular, d < 2, axial, oblique);
    std::vector<Func> directional;
    Func first, last;
    for (int pass = 0; pass < (refine ? 3 : 1); pass++)
      {
        Func green, isolated, paired, rgb;
        Expr value = estimate;
        if (pass)
          {
            const auto sample = [&] (int i)
              {
                const auto v = last (x + i * qx, y + i * qy, d);
                return select (red, v[0], v[2]);
              };
            const Expr corrected = fma (3.f, center,
                                        diagonal (-2) + 2.f * diagonal (1)
                                            - sample (-2) - 2.f * sample (1));
            value
                = select (transverse, perpendicular, corrected * (1.f / 3.f));
          }
        // rounding before a comparison can change which directions contribute
        green (x, y, d) = select (
            side,
            clamp (strict_float (value), limits (x, y)[0], limits (x, y)[1]),
            center);

        const Expr near_red = color (x + 1, y) == 0;
        const auto h = _solitary (raw, green, x, y, d, near_red, 1, 0);
        const auto v = _solitary (raw, green, x, y, d, !near_red, 0, 1);
        // compare distances, not squared costs, when resolving near ties. a
        // one-ulp difference in green must not flip the interpolated direction
        const Expr resolution = 0x1p-20f * max (1.f, abs (center));
        const Expr horizontal
            = d == 0 || (d > 1 && sqrt (v.cost) - sqrt (h.cost) > resolution);
        isolated (x, y, d)
            = strict_float (Tuple (select (horizontal, h.red, v.red),
                                   select (horizontal, h.blue, v.blue)));

        const Expr g = green (x, y, d);
        const Expr ax = select (py == 0, 1, 0), ay = 1 - ax;
        const Expr a = green (x + ax, y + ay, d),
                   b = green (x - ax, y - ay, d);
        const Expr u = green (x + 3 * ay, y + 3 * ax, d),
                   w = green (x - 3 * ay, y - 3 * ax, d);
        const Expr near = select (red, isolated (x - px, y - py, d)[1],
                                  isolated (x - px, y - py, d)[0]);
        const Expr use_pair = !transverse
                              || 2.f * (abs (g - u) + abs (g - w))
                                         - (abs (g - a) + abs (g - b))
                                     > resolution;
        const Expr opposite = .5f
                              * strict_float (select (
                                  use_pair, along (1) + near + 2.f * g - a - b,
                                  across (3) + across (-3) + 2.f * g - u - w));
        paired (x, y, d) = Tuple (
            select (!side, isolated (x, y, d)[0], red, center, opposite),
            select (!side, isolated (x, y, d)[1], red, opposite, center));

        // the one-pass method fills only the two cardinal planes at 2x2 greens
        const Expr dx = select (d == 1, 0, d == 3, py, -px);
        const Expr dy = select (d == 0, 0, d == 2, -px, -py);
        const Expr asymmetric = d < 2 || (px == py) == (d == 2);
        const Expr step = select (asymmetric, -2, -1);
        const Expr gx = green (x + dx, y + dy, d),
                   gy = green (x + step * dx, y + step * dy, d);
        const auto complete = [&] (int channel)
          {
            const Expr p = paired (x + dx, y + dy, d)[channel],
                       q = paired (x + step * dx, y + step * dy, d)[channel];
            const Expr interp = select (
                asymmetric,
                (fma (3.f, g, -2.f * gx) - gy + 2.f * p + q) * (1.f / 3.f),
                .5f * (2.f * g - gx - gy + p + q));
            return select (corner, select (refine || d < 2, interp, 0.f),
                           paired (x, y, d)[channel]);
          };
        rgb (x, y, d) = strict_float (Tuple (complete (0), g, complete (1)));
        directional.insert (directional.end (),
                            { green, isolated, paired, rgb });
        if (fdc)
          {
            // both diagonal estimates at a 2x2 green use the mean of the
            // cardinal estimates
            Func filled;
            const auto fill = [&] (int k)
              {
                return select (corner && d >= 2,
                               .5f * (rgb (x, y, 0)[k] + rgb (x, y, 1)[k]),
                               rgb (x, y, d)[k]);
              };
            filled (x, y, d) = Tuple (fill (0), rgb (x, y, d)[1], fill (2));
            rgb = filled;
          }
        if (!pass)
          first = rgb;
        last = rgb;
      }

    const int ndir = refine ? 8 : 4;
    Func derivative, threshold, homogeneous, vertical, score;
    const Expr dir = d % 4;
    const Expr dx = select (dir == 1, 0, dir == 3, -1, 1);
    const Expr dy = select (dir == 0, 0, 1);
    const auto curvature = [&] (Func rgb)
      {
        const dt::RGB a = _ypbpr (rgb, x + dx, y + dy, dir);
        const dt::RGB b = _ypbpr (rgb, x - dx, y - dy, dir);
        const dt::RGB p = _ypbpr (rgb, x, y, dir);
        Expr cost = 0.f;
        for (int i = 0; i < 3; i++)
          {
            const Expr delta = 2.f * p[i] - a[i] - b[i];
            cost = fma (delta, delta, cost);
          }
        return cost;
      };
    derivative (x, y, d)
        = strict_float (select (d < 4, curvature (first), curvature (last)));
    Expr smallest = derivative (x, y, 0);
    for (int i = 1; i < ndir; i++)
      smallest = min (smallest, derivative (x, y, i));
    // a flat region can leave squared roundoff in any of the directions.
    // use the same noise floor when FDC consumes these homogeneity scores
    threshold (x, y) = max (8.f * smallest, 1e-10f);
    Expr count = 0;
    for (int j = -1; j <= 1; j++)
      for (int i = -1; i <= 1; i++)
        count += cast<int> (derivative (x + i, y + j, d) <= threshold (x, y));
    homogeneous (x, y, d) = count;
    Expr column = 0, row = 0;
    for (int i = -2; i <= 2; i++)
      column += homogeneous (x, y + i, d);
    vertical (x, y, d) = column;
    for (int i = -2; i <= 2; i++)
      row += vertical (x + i, y, d);
    score (x, y, d) = row;
    directional.insert (directional.end (),
                        { derivative, homogeneous, vertical, score });

    Expr best = score (x, y, 0);
    for (int i = 1; i < ndir; i++)
      best = max (best, score (x, y, i));
    const Expr minimum = best - (best >> 3);
    dt::RGB total = { 0.f, 0.f, 0.f };
    Expr weight = 0.f, direction = 0.f;
    for (int i = 0; i < ndir; i++)
      {
        Expr keep = score (x, y, i) >= minimum;
        if (refine)
          keep = keep && score (x, y, i) >= score (x, y, i ^ 4);
        const auto sample = (i < 4 ? first : last) (x, y, i % 4);
        for (int k = 0; k < 3; k++)
          total[k] += select (keep, sample[k], 0.f);
        const Expr w = select (keep, 1.f, 0.f);
        weight += w;
        direction += w * (i == 0 ? 1.f : i == 1 ? 0.f : .5f);
      }
    std::vector<Func> planes{ raw, color, limits, threshold };
    for (Expr &v : total)
      v /= weight;
    if (fdc)
      total = frequency_chroma (x, y, d, raw, direction / weight, total, pure,
                                planes, directional);
    Expr result = max (0.f, mux (c, { total[0], total[1], total[2] }));
    if (!fdc)
      {
        const Expr border = dt::vng_linear (raw, color, edge, x, y, c);
        const Expr interior = edge (x, y) >= (refine ? 17 : 12);
        result = select (likely (interior), result, border);
      }
    output (x, y, c) = select (c == 3, 1.f, result);

    input.dim (2).set_bounds (0, 1).set_stride (1);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    Var xi, yi;
    if (device_target.has_gpu_feature ())
      {
        // keep the direction planes bounded even for full sensor exports
        Var band, di;
        output.split (y, band, y, 256, TailStrategy::GuardWithIf)
            .gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        for (Func f : planes)
          f.compute_at (output, band)
              .gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        for (Func f : directional)
          f.compute_at (output, band)
              .gpu_tile (x, y, d, xi, yi, di, 16, 16, 1,
                         TailStrategy::GuardWithIf);
      }
    else
      {
        const int lanes = device_target.natural_vector_size<float> ();
        output.tile (x, y, xi, yi, 128, 64, TailStrategy::GuardWithIf)
            .vectorize (xi, lanes, TailStrategy::GuardWithIf)
            .parallel (y);
        directional.insert (directional.end (), planes.begin (),
                            planes.end ());
        for (Func f : directional)
          f.compute_at (output, x).vectorize (x, lanes,
                                              TailStrategy::GuardWithIf);
      }
  }
};

template <bool refine>
class Markesteijn : public Generator<Markesteijn<refine>>
{
public:
  Xtrans mosaic;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    mosaic.reconstruct (this->get_target (), output, refine);
  }
};

class Fdc : public Generator<Fdc>
{
public:
  Xtrans mosaic;
  Input<int> pure{ "pure" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    mosaic.reconstruct (get_target (), output, false, pure);
  }
};
}

HALIDE_REGISTER_GENERATOR (Fdc, dt_demosaic_fdc)
HALIDE_REGISTER_GENERATOR (Markesteijn<false>, dt_demosaic_markesteijn)
HALIDE_REGISTER_GENERATOR (Markesteijn<true>, dt_demosaic_markesteijn3)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
