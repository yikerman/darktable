/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
using dt::RGB;

struct Matrix
{
  GeneratorInput<float[9]> to_lut{ "to_lut" }, to_work{ "to_work" };

  RGB
  encode (const RGB &rgb)
  {
    return dt::transform (to_lut, rgb);
  }
  RGB
  decode (const RGB &rgb)
  {
    return dt::transform (to_work, rgb);
  }
};

struct Curves : Matrix
{
  GeneratorInput<Buffer<float, 1>[3]> work_in{ "work_in" };
  GeneratorInput<float[9]> work_in_coeff{ "work_in_coeff" };
  GeneratorInput<Buffer<float, 1>[3]> lut_out{ "lut_out" };
  GeneratorInput<float[9]> lut_out_coeff{ "lut_out_coeff" };
  GeneratorInput<Buffer<float, 1>[3]> lut_in{ "lut_in" };
  GeneratorInput<float[9]> lut_in_coeff{ "lut_in_coeff" };
  GeneratorInput<Buffer<float, 1>[3]> work_out{ "work_out" };
  GeneratorInput<float[9]> work_out_coeff{ "work_out_coeff" };

  RGB
  encode (const RGB &rgb)
  {
    const RGB linear = dt::apply_trc (rgb, work_in, work_in_coeff);
    return dt::apply_trc (Matrix::encode (linear), lut_out, lut_out_coeff);
  }

  RGB
  decode (const RGB &rgb)
  {
    const RGB linear = dt::apply_trc (rgb, lut_in, lut_in_coeff);
    return dt::apply_trc (Matrix::decode (linear), work_out, work_out_coeff);
  }
};

template <typename Profiles> class Lut3D : public Generator<Lut3D<Profiles>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 4>> cube{ "cube" };
  GeneratorInput<int> interpolation{ "interpolation" };
  Profiles profiles;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  RGB
  interpolate (const RGB &rgb)
  {
    RGB lo, hi, delta;
    for (int i = 0; i < 3; i++)
      {
        const Expr last = cube.dim (i + 1).extent () - 1;
        // round before subtracting the cell index. Contraction can turn a tie
        // into a strict ordering and select a different pyramid face
        const Expr value = strict_float (clamp (rgb[i], 0.f, 1.f) * last);
        // upper endpoints belong to the last cell, with a fractional part of
        // one
        lo[i] = clamp (cast<int> (value), 0, max (0, last - 1));
        hi[i] = min (lo[i] + 1, last);
        delta[i] = value - lo[i];
      }
    const Expr r = delta[0], g = delta[1], b = delta[2];
    const Expr largest = max (r, g, b), smallest = min (r, g, b);
    const Expr middle = max (min (r, g), min (max (r, g), b));
    RGB result;
    for (int i = 0; i < 3; i++)
      {
        const Expr p000 = cube (i, lo[0], lo[1], lo[2]);
        const Expr p100 = cube (i, hi[0], lo[1], lo[2]);
        const Expr p010 = cube (i, lo[0], hi[1], lo[2]);
        const Expr p110 = cube (i, hi[0], hi[1], lo[2]);
        const Expr p001 = cube (i, lo[0], lo[1], hi[2]);
        const Expr p101 = cube (i, hi[0], lo[1], hi[2]);
        const Expr p011 = cube (i, lo[0], hi[1], hi[2]);
        const Expr p111 = cube (i, hi[0], hi[1], hi[2]);

        // tetrahedra follow the three axes in descending order of fractional
        // distance
        const Expr first
            = select (largest == r, p100, largest == g, p010, p001);
        const Expr second
            = select (smallest == r, p011, smallest == g, p101, p110);
        const Expr tetra = (1.f - largest) * p000 + (largest - middle) * first
                           + (middle - smallest) * second + smallest * p111;

        const Expr rg = lerp (lerp (p000, p100, r), lerp (p010, p110, r), g);
        const Expr trilinear = lerp (
            rg, lerp (lerp (p001, p101, r), lerp (p011, p111, r), g), b);
        // pyramid interpolation uses a bilinear face and the opposite corner
        const Expr gb = lerp (lerp (p000, p010, g), lerp (p001, p011, g), b);
        const Expr rb = lerp (lerp (p000, p100, r), lerp (p001, p101, r), b);
        const Expr pyramid
            = select (g > r && b > r, gb + (p111 - p011) * r, r > g && b > g,
                      rb + (p111 - p101) * g, rg + (p111 - p110) * b);
        result[i] = select (interpolation == 0, tetra, interpolation == 1,
                            trilinear, pyramid);
      }
    return result;
  }

  void
  generate ()
  {
    Var x, y, c;
    cube.dim (0).set_bounds (0, 3);
    for (int i = 1; i <= 3; i++)
      cube.dim (i).set_min (0);
    const RGB rgb = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    const RGB result = profiles.decode (interpolate (profiles.encode (rgb)));
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (x, y, 3) });
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Lut3D<Matrix>, dt_lut3d)
HALIDE_REGISTER_GENERATOR (Lut3D<Curves>, dt_lut3d_trc)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
