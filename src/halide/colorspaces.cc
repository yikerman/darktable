/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "hdr.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

struct Linear
{
  dt::RGB operator()(const dt::RGB &rgb) const { return rgb; }
};

template<bool Decode>
struct HDR
{
  GeneratorInput<int> transfer{ Decode ? "input_transfer" : "work_transfer" };

  dt::RGB operator()(const dt::RGB &rgb) const
  {
    return Decode ? dt::decode_hdr(rgb, transfer) : dt::encode_hdr(rgb, transfer);
  }
};

template<bool Source>
struct Curves
{
  GeneratorInput<Buffer<float, 1>[3]> luts{ Source ? "input_luts" : "work_luts" };
  GeneratorInput<float[9]> coeff{ Source ? "input_coeff" : "work_coeff" };

  dt::RGB operator()(const dt::RGB &v) const { return dt::apply_trc(v, luts, coeff); }
};

struct FromLab
{
  dt::RGB operator()(const dt::RGB &lab) const { return dt::lab_to_xyz(lab); }
};

struct ToLab
{
  dt::RGB operator()(const dt::RGB &xyz) const { return dt::xyz_to_lab(xyz); }
};

template<typename Decode, typename Encode>
class Convert : public Generator<Convert<Decode, Encode>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float[9]> matrix{ "matrix" };
  Decode decode;
  Encode encode;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const dt::RGB v = { input(x, y, 0), input(x, y, 1), input(x, y, 2) };
    const dt::RGB result = encode(dt::transform(matrix, decode(v)));
    output(x, y, c) = mux(c, { result[0], result[1], result[2], input(x, y, 3) });
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};

using RGBToLab = Convert<Linear, ToLab>;
using LabToRGB = Convert<FromLab, Linear>;
using HDRToLab = Convert<HDR<true>, ToLab>;
using LabToHDR = Convert<FromLab, HDR<false>>;
using TRCToLab = Convert<Curves<true>, ToLab>;
using LabToTRC = Convert<FromLab, Curves<false>>;
}

HALIDE_REGISTER_GENERATOR(RGBToLab, dt_rgb_to_lab)
HALIDE_REGISTER_GENERATOR(LabToRGB, dt_lab_to_rgb)
HALIDE_REGISTER_GENERATOR(HDRToLab, dt_hdr_to_lab)
HALIDE_REGISTER_GENERATOR(LabToHDR, dt_lab_to_hdr)
HALIDE_REGISTER_GENERATOR(TRCToLab, dt_trc_to_lab)
HALIDE_REGISTER_GENERATOR(LabToTRC, dt_lab_to_trc)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
