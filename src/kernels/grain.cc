/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

static constexpr int permutation[]
    = { 151, 160, 137, 91,  90,  15,  131, 13,  201, 95,  96,  53,  194, 233,
        7,   225, 140, 36,  103, 30,  69,  142, 8,   99,  37,  240, 21,  10,
        23,  190, 6,   148, 247, 120, 234, 75,  0,   26,  197, 62,  94,  252,
        219, 203, 117, 35,  11,  32,  57,  177, 33,  88,  237, 149, 56,  87,
        174, 20,  125, 136, 171, 168, 68,  175, 74,  165, 71,  134, 139, 48,
        27,  166, 77,  146, 158, 231, 83,  111, 229, 122, 60,  211, 133, 230,
        220, 105, 92,  41,  55,  46,  245, 40,  244, 102, 143, 54,  65,  25,
        63,  161, 1,   216, 80,  73,  209, 76,  132, 187, 208, 89,  18,  169,
        200, 196, 135, 130, 116, 188, 159, 86,  164, 100, 109, 198, 173, 186,
        3,   64,  52,  217, 226, 250, 124, 123, 5,   202, 38,  147, 118, 126,
        255, 82,  85,  212, 207, 206, 59,  227, 47,  16,  58,  17,  182, 189,
        28,  42,  223, 183, 170, 213, 119, 248, 152, 2,   44,  154, 163, 70,
        221, 153, 101, 155, 167, 43,  172, 9,   129, 22,  39,  253, 19,  98,
        108, 110, 79,  113, 224, 232, 178, 185, 112, 104, 218, 246, 97,  228,
        251, 34,  242, 193, 238, 210, 144, 12,  191, 179, 162, 241, 81,  51,
        145, 235, 249, 14,  239, 107, 49,  192, 214, 31,  181, 199, 106, 157,
        184, 84,  204, 176, 115, 121, 50,  45,  127, 4,   150, 254, 138, 236,
        205, 93,  222, 114, 67,  29,  24,  72,  243, 141, 128, 195, 78,  66,
        215, 61,  156, 180 };

static Expr
_simplex (const Buffer<int, 1> &perm, Expr x, Expr y, Expr z)
{
  const Expr skew = (x + y + z) / 3.f;
  const Expr i = cast<int> (floor (x + skew));
  const Expr j = cast<int> (floor (y + skew));
  const Expr k = cast<int> (floor (z + skew));
  const Expr unskew = (i + j + k) / 6.f;
  x = x - i + unskew;
  y = y - j + unskew;
  z = z - k + unskew;

  const auto corner = [&] (Expr di, Expr dj, Expr dk, float offset)
    {
      const Expr dx = x - di + offset, dy = y - dj + offset,
                 dz = z - dk + offset;
      const Expr g
          = perm ((i + di + perm ((j + dj + perm ((k + dk) & 255)) & 255))
                  & 255)
            % 12;
      // the twelve gradients are signed pairs on the xy, xz and yz planes
      const Expr u = select (g < 8, dx, dy), v = select (g < 4, dy, dz);
      const Expr dot
          = select ((g & 1) == 0, u, -u) + select ((g & 2) == 0, v, -v);
      const Expr t = max (.6f - dx * dx - dy * dy - dz * dz, 0.f);
      return t * t * t * t * dot;
    };

  // walk the corners in descending axis order, breaking ties x before y before
  // z
  const Expr xy = x >= y, xz = x >= z, yz = y >= z;
  const Expr n0 = corner (0, 0, 0, 0.f);
  const Expr n1 = corner (cast<int> (xy && xz), cast<int> (!xy && yz),
                          cast<int> (!xz && !yz), 1.f / 6.f);
  const Expr n2 = corner (cast<int> (xy || xz), cast<int> (!xy || yz),
                          cast<int> (!xz || !yz), 2.f / 6.f);
  const Expr n3 = corner (1, 1, 1, .5f);
  return 32.f * (n0 + n1 + n2 + n3);
}

class Grain : public Generator<Grain>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[3]> frequency{ "frequency" }, phase_x{ "phase_x" },
      phase_y{ "phase_y" };
  Input<float> strength{ "strength" }, delta{ "delta" };
  Input<int> samples{ "samples" }, response_size{ "response_size" };
  Output<Buffer<float, 3>> output{ "output" };

  Expr
  paper (Expr noise, Expr lightness)
  {
    Var i, j;
    Func response;
    const Expr extent = response_size - 1;
    const Expr density = cast<float> (j) / extent;
    const Expr offset = cast<float> (i) / extent - .5f;
    const Expr span = 1.f + 2.f * delta;
    // compose the inverse and forward paper curves without the intermediate
    // log
    const Expr exposed = density + delta;
    const Expr rest = (1.f - density) + delta;
    response (i, j)
        = 100.f
          * (span * exposed / (exposed + rest * exp (-4.f * offset / span))
             - exposed);
    response.compute_root ()
        .bound (i, 0, response_size)
        .bound (j, 0, response_size);
    if (get_target ().has_gpu_feature ())
      {
        Var ii, ji;
        response.gpu_tile (i, j, ii, ji, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      response.vectorize (i, get_target ().natural_vector_size<float> (),
                          TailStrategy::GuardWithIf);

    const Expr u = clamp (noise + .5f, 0.f, 1.f) * extent;
    const Expr v = clamp (lightness / 100.f, 0.f, 1.f) * extent;
    const Expr x = clamp (cast<int> (u), 0, extent - 1);
    const Expr y = clamp (cast<int> (v), 0, extent - 1);
    const Expr low = lerp (response (x, y), response (x, y + 1), v - y);
    const Expr high
        = lerp (response (x + 1, y), response (x + 1, y + 1), v - y);
    return lerp (low, high, u - x);
  }

  void
  generate ()
  {
    Var x, y, c;
    Buffer<int, 1> perm (256);
    for (int i = 0; i < 256; i++)
      perm (i) = permutation[i];

    // zoomed out views integrate three octaves over a 21-point Fibonacci
    // lattice
    RDom r (0, 3, 0, samples);
    const Expr u = r.y / 21.f, v = r.y * (34.f / 21.f);
    const Expr scale = mux (r.x, { frequency[0], frequency[1], frequency[2] });
    const Expr shift_x = mux (r.x, { phase_x[0], phase_x[1], phase_x[2] });
    const Expr shift_y = mux (r.x, { phase_y[0], phase_y[1], phase_y[2] });
    const Expr amplitude = mux (r.x, { .234f, .785f, 1.215f });
    const Expr sx = (x + u) * scale + shift_x;
    const Expr sy = (y + (v - floor (v))) * scale + shift_y;
    const Expr noise
        = sum (r, amplitude * _simplex (perm, sx, sy, cast<float> (r.x)))
          / samples;

    const Expr lightness = input (x, y, 0);
    const Expr result = lightness + paper (noise * strength, lightness);
    output (x, y, c) = select (c == 0, result, input (x, y, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Grain, dt_grain)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
