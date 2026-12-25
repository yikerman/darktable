/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include "transfer.h"

namespace
{
using namespace Halide;

struct InputSpace
{
  GeneratorInput<int> transfer{ "input_transfer" }, lab{ "input_lab" };

  dt::RGB
  operator() (const dt::RGB &v) const
  {
    const dt::RGB xyz = dt::lab_to_xyz (v);
    dt::RGB result = dt::decode_hdr (v, transfer);
    for (int k = 0; k < 3; k++)
      result[k] = select (lab != 0, xyz[k], result[k]);
    return result;
  }
};

struct DngLook
{
  GeneratorInput<Buffer<float, 4>> map{ "map" };
  GeneratorInput<float[9]> from_prophoto{ "from_prophoto" };
  GeneratorInput<float> exposure{ "exposure" };
  GeneratorInput<int> encoding{ "encoding" };

  dt::RGB
  lookup (const dt::RGB &hsv)
  {
    map.dim (0).set_bounds (0, 3);
    for (int i = 1; i < 4; i++)
      map.dim (i).set_min (0);

    // hue wraps at one turn. Saturation and value include both endpoints
    const Expr ns = map.dim (1).extent (), nh = map.dim (2).extent (),
               nv = map.dim (3).extent ();
    const Expr h = hsv[0] * nh, s = clamp (hsv[1], 0.f, 1.f) * (ns - 1);
    const Expr v = clamp (hsv[2], 0.f, 1.f) * (nv - 1);
    const Expr h0 = clamp (cast<int> (h), 0, nh - 1), h1 = (h0 + 1) % nh;
    const Expr s0 = clamp (cast<int> (s), 0, ns - 1),
               s1 = min (s0 + 1, ns - 1);
    const Expr v0 = clamp (cast<int> (v), 0, nv - 1),
               v1 = min (v0 + 1, nv - 1);
    dt::RGB correction;
    for (int k = 0; k < 3; k++)
      {
        const auto plane = [&] (Expr z)
          {
            return lerp (lerp (map (k, s0, h0, z), map (k, s1, h0, z), s - s0),
                         lerp (map (k, s0, h1, z), map (k, s1, h1, z), s - s0),
                         h - h0);
          };
        correction[k] = lerp (plane (v0), plane (v1), v - v0);
      }
    return correction;
  }

  dt::RGB
  operator() (dt::RGB prophoto)
  {
    // the map is defined at the exposure before white balance
    for (auto &channel : prophoto)
      channel /= exposure;
    dt::RGB hsv = dt::rgb_to_hsv (prophoto);
    hsv[2] = select (encoding == 1, dt::encode_srgb (clamp (hsv[2], 0.f, 1.f)),
                     hsv[2]);
    const dt::RGB correction = lookup (hsv);
    const Expr hue = hsv[0] + correction[0] / 360.f;
    const Expr value = hsv[2] * correction[2];
    hsv[0] = hue - floor (hue);
    hsv[1] = clamp (hsv[1] * correction[1], 0.f, 1.f);
    hsv[2] = clamp (select (encoding == 1, dt::decode_srgb (value), value),
                    0.f, 1.f);
    prophoto = dt::hsv_to_rgb (hsv);
    for (auto &channel : prophoto)
      channel *= exposure;
    return dt::transform (from_prophoto, prophoto);
  }
};

template <typename Decode, typename Encode, typename Look = dt::LinearRGB>
class Colorin : public Generator<Colorin<Decode, Encode, Look>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float[3]> correction{ "correction" };
  GeneratorInput<float[9]> matrix{ "matrix" }, from_gamut{ "from_gamut" };
  GeneratorInput<int> blue_mapping{ "blue_mapping" }, clip{ "clip" },
      output_rgb{ "output_rgb" };
  Decode decode;
  Look look;
  Encode encode;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    dt::RGB cam;
    for (int k = 0; k < 3; k++)
      cam[k] = input (x, y, k) * correction[k];

    cam = decode (cam);

    const Expr sum = cam[0] + cam[1] + cam[2];
    const Expr blue = cam[2] / sum;
    const Expr delta
        = select (blue_mapping != 0 && sum > 0.f && blue > .5f,
                  (blue - .5f) * 2.f * min (1.f, sum * 2.f) * .11f, 0.f);
    cam[1] += delta;
    cam[2] -= delta;

    dt::RGB linear = dt::transform (matrix, cam);
    dt::RGB clipped;
    for (int k = 0; k < 3; k++)
      clipped[k] = clamp (linear[k], 0.f, 1.f);
    const dt::RGB mapped = dt::transform (from_gamut, clipped);
    for (int k = 0; k < 3; k++)
      linear[k] = select (clip != 0, mapped[k], linear[k]);

    linear = look (linear);
    const dt::RGB lab = dt::xyz_to_lab (linear);
    const dt::RGB rgb = encode (linear);
    output (x, y, c) = select (
        output_rgb != 0, mux (c, { rgb[0], rgb[1], rgb[2], input (x, y, 3) }),
        mux (c, { lab[0], lab[1], lab[2], 0.f }));
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};

using Linear = Colorin<dt::LinearRGB, dt::LinearRGB>;
using Direct = Colorin<InputSpace, dt::HDRTransfer<false>>;
using DecodeTRC = Colorin<dt::ProfileCurves<true>, dt::HDRTransfer<false>>;
using EncodeTRC = Colorin<InputSpace, dt::ProfileCurves<false>>;
using BothTRC = Colorin<dt::ProfileCurves<true>, dt::ProfileCurves<false>>;
using Dng = Colorin<dt::LinearRGB, dt::HDRTransfer<false>, DngLook>;
using DngTRC = Colorin<dt::LinearRGB, dt::ProfileCurves<false>, DngLook>;
}

HALIDE_REGISTER_GENERATOR (Linear, dt_colorin)
HALIDE_REGISTER_GENERATOR (Direct, dt_colorin_hdr)
HALIDE_REGISTER_GENERATOR (DecodeTRC, dt_colorin_decode)
HALIDE_REGISTER_GENERATOR (EncodeTRC, dt_colorin_encode)
HALIDE_REGISTER_GENERATOR (BothTRC, dt_colorin_curves)
HALIDE_REGISTER_GENERATOR (Dng, dt_colorin_dng)
HALIDE_REGISTER_GENERATOR (DngTRC, dt_colorin_dng_trc)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
