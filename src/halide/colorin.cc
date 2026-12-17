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

  dt::RGB operator()(const dt::RGB &v) const
  {
    const dt::RGB xyz = dt::lab_to_xyz(v);
    dt::RGB result = dt::decode_hdr(v, transfer);
    for(int k = 0; k < 3; k++) result[k] = select(lab != 0, xyz[k], result[k]);
    return result;
  }
};

template<typename Decode, typename Encode>
class Colorin : public Generator<Colorin<Decode, Encode>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float[3]> correction{ "correction" };
  GeneratorInput<float[9]> matrix{ "matrix" }, from_gamut{ "from_gamut" };
  GeneratorInput<int> blue_mapping{ "blue_mapping" }, clip{ "clip" }, output_rgb{ "output_rgb" };
  Decode decode;
  Encode encode;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    dt::RGB cam;
    for(int k = 0; k < 3; k++) cam[k] = input(x, y, k) * correction[k];

    cam = decode(cam);

    const Expr sum = cam[0] + cam[1] + cam[2];
    const Expr blue = cam[2] / sum;
    const Expr delta = select(blue_mapping != 0 && sum > 0.f && blue > .5f,
                              (blue - .5f) * 2.f * min(1.f, sum * 2.f) * .11f, 0.f);
    cam[1] += delta;
    cam[2] -= delta;

    dt::RGB linear = dt::transform(matrix, cam);
    dt::RGB clipped;
    for(int k = 0; k < 3; k++) clipped[k] = clamp(linear[k], 0.f, 1.f);
    const dt::RGB mapped = dt::transform(from_gamut, clipped);
    for(int k = 0; k < 3; k++) linear[k] = select(clip != 0, mapped[k], linear[k]);

    const dt::RGB lab = dt::xyz_to_lab(linear);
    const dt::RGB rgb = encode(linear);
    output(x, y, c) = select(output_rgb != 0,
                             mux(c, { rgb[0], rgb[1], rgb[2], input(x, y, 3) }),
                             mux(c, { lab[0], lab[1], lab[2], 0.f }));
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};

using Linear = Colorin<dt::LinearRGB, dt::LinearRGB>;
using Direct = Colorin<InputSpace, dt::HDRTransfer<false>>;
using DecodeTRC = Colorin<dt::ProfileCurves<true>, dt::HDRTransfer<false>>;
using EncodeTRC = Colorin<InputSpace, dt::ProfileCurves<false>>;
using BothTRC = Colorin<dt::ProfileCurves<true>, dt::ProfileCurves<false>>;
}

HALIDE_REGISTER_GENERATOR(Linear, dt_colorin)
HALIDE_REGISTER_GENERATOR(Direct, dt_colorin_hdr)
HALIDE_REGISTER_GENERATOR(DecodeTRC, dt_colorin_decode)
HALIDE_REGISTER_GENERATOR(EncodeTRC, dt_colorin_encode)
HALIDE_REGISTER_GENERATOR(BothTRC, dt_colorin_curves)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
