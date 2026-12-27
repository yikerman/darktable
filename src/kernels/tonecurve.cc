/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include "rgb_norms.h"

#include <limits>

namespace
{
using namespace Halide;

// the reference uses these fixed ProPhoto matrices even when another
// working space supplied the image (common/colorspaces_inline_conversions.h)
constexpr std::array to_rgb{ 1.3459433f, -.5445989f, 0.f,
                             -.2556075f, 1.5081673f, 0.f,
                             -.0511118f, .0205351f,  1.2118128f };
constexpr std::array to_xyz{ .7976749f, .2880402f, 0.f,
                             .1351917f, .7118741f, 0.f,
                             .0313534f, .0000857f, .8252100f };

// reserve headroom for D50 normalization, and for the negative branch
// of xyz_to_lab (kappa / 116 followed by a difference scaled by 500)
Expr
_linear_limit (Expr value)
{
  constexpr auto limit = std::numeric_limits<float>::max ();
  return clamp (dt::finite_curve (value), -limit / 16384, limit / 2);
}

class ToneCurveDerive : public Generator<ToneCurveDerive>
{
public:
  Input<Buffer<float, 1>> lightness{ "lightness" };
  Input<int> rgb{ "rgb" };
  Output<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    Var i;
    lightness.dim (0).set_bounds (0, 65536);
    const Expr v = cast<float> (i) / 65536.f;
    const dt::RGB gray{ v, v, v };
    auto lab = dt::xyz_to_lab (dt::transform (to_xyz, gray));
    const Expr index
        = cast<int> (clamp (lab[0] * (65536.f / 100.f), 0.f, 65535.f));
    lab[0] = lightness (index);
    // XYZ uses only Y, independent of a* and b*. the Y row sums to one
    const auto xyz = dt::lab_to_xyz (lab);
    output (i) = select (rgb != 0, dt::transform (to_rgb, xyz)[1], xyz[1]);
    output.bound (i, 0, 65536)
        .vectorize (i, get_target ().natural_vector_size<float> ());
  }
};

class ToneCurveChannels : public Generator<ToneCurveChannels>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>[3]> tables{ "tables" };
  Input<float[9]> right{ "right" };
  Input<float[6]> left{ "left" };
  Input<int> unbound{ "unbound" };
  Output<Buffer<float, 3>> output{ "output" };

  Expr
  chroma (Expr component, int channel)
  {
    const int r = 3 * channel, l = 3 * (channel - 1);
    const std::array<Expr, 3> high = { right[r], right[r + 1], right[r + 2] };
    const std::array<Expr, 3> low = { left[l], left[l + 1], left[l + 2] };
    const Expr value = (component + 128.f) / 256.f;
    const Expr index = cast<int> (clamp (value * 65536.f, 0.f, 65535.f));
    const Expr sample = tables[channel](index);
    // chroma uses the table at the endpoints and mirrors the low-side fit
    return dt::finite_curve (
        select (unbound == 0, sample, value > 1.f / high[0],
                dt::eval_exp (high, value), value < 1.f - 1.f / low[0],
                dt::eval_exp (low, 1.f - value), sample));
  }

  void
  generate ()
  {
    Var x, y, c;
    for (int i = 0; i < 3; i++)
      tables[i].dim (0).set_bounds (0, 65536);
    const Expr lightness = dt::curve (tables[0], right,
                                      input (x, y, 0) / 100.f, 1.f / right[0]);
    output (x, y, c)
        = mux (c, { dt::finite_curve (lightness), chroma (input (x, y, 1), 1),
                    chroma (input (x, y, 2), 2), input (x, y, 3) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

template <bool XYZ>
class ToneCurveLinked : public Generator<ToneCurveLinked<XYZ>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> table{ "table" };
  GeneratorInput<float[3]> fit{ "fit" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    table.dim (0).set_bounds (0, 65536);
    const dt::RGB lab = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    const Expr end = 1.f / fit[0];
    dt::RGB result;
    if constexpr (XYZ)
      {
        dt::RGB xyz = dt::lab_to_xyz (lab);
        for (auto &v : xyz)
          v = _linear_limit (dt::curve (table, fit, v, end));
        result = dt::xyz_to_lab (xyz);
      }
    else
      {
        const Expr value = lab[0] / 100.f;
        const Expr mapped
            = dt::finite_curve (dt::curve (table, fit, value, end));
        const Expr ratio = select (value > .01f, mapped / lab[0],
                                   table (int (.01f * 65536)));
        result = { mapped, dt::finite_curve (lab[1] * ratio),
                   dt::finite_curve (lab[2] * ratio) };
      }
    output (x, y, c) = strict_float (
        mux (c, { result[0], result[1], result[2], input (x, y, 3) }));
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};

class ToneCurveRGB : public Generator<ToneCurveRGB>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> table{ "table" };
  Input<float[3]> fit{ "fit" };
  dt::RGBNorm norm;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    table.dim (0).set_bounds (0, 65536);
    const dt::RGB lab = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    const auto xyz = dt::lab_to_xyz (lab);
    auto rgb = dt::transform (to_rgb, xyz);
    const Expr end = 1.f / fit[0];
    // the basic power norm is homogeneous. scale before cubing HDR RGB
    const Expr largest = max (abs (rgb[0]), abs (rgb[1]), abs (rgb[2]));
    const Expr scale = select (largest > 1e12f, 1e-12f, 1.f);
    const Expr value
        = norm ({ rgb[0] * scale, rgb[1] * scale, rgb[2] * scale }) / scale;
    const Expr ratio = select (
        value > 0.f,
        dt::finite_curve (dt::curve (table, fit, value, end) / value), 1.f);
    for (auto &v : rgb)
      v = _linear_limit (dt::curve (table, fit, v, end));
    auto mapped = dt::transform (to_xyz, rgb);
    // a common factor commutes with the matrix
    Expr cubic = norm.method != 0;
    for (int i = 0; i < 3; ++i)
      {
        const Expr scaled = xyz[i] * ratio;
        mapped[i]
            = select (norm.method == 0, mapped[i], _linear_limit (scaled));
        const float knee = dt::d50[i] * (216.f / 24389.f);
        cubic = cubic && xyz[i] > knee && scaled > knee
                && scaled <= std::numeric_limits<float>::max () / 2;
      }
    auto result = dt::xyz_to_lab (mapped);
    // above the CIELAB knee all three cube roots scale alike. factoring
    // before subtraction keeps neutral highlights neutral even at high gain
    const Expr gain = (result[0] + 16.f) / (lab[0] + 16.f);
    for (int i = 1; i < 3; ++i)
      result[i] = select (cubic, lab[i] * gain, result[i]);
    output (x, y, c) = strict_float (
        mux (c, { result[0], result[1], result[2], input (x, y, 3) }));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (ToneCurveDerive, dt_tonecurve_derive)
HALIDE_REGISTER_GENERATOR (ToneCurveChannels, dt_tonecurve_channels)
HALIDE_REGISTER_GENERATOR (ToneCurveLinked<false>, dt_tonecurve_lab)
HALIDE_REGISTER_GENERATOR (ToneCurveLinked<true>, dt_tonecurve_xyz)
HALIDE_REGISTER_GENERATOR (ToneCurveRGB, dt_tonecurve_rgb)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
