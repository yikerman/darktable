/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/color_types.h"
#include "pointwise.h"
#include "reduction.h"
#include "transfer.h"

namespace
{
using namespace Halide;

struct FromLab
{
  dt::RGB
  operator() (const dt::RGB &lab) const
  {
    return dt::lab_to_xyz (lab);
  }
};

struct ToLab
{
  dt::RGB
  operator() (const dt::RGB &xyz) const
  {
    return dt::xyz_to_lab (xyz);
  }
};

struct SDRInput
{
  GeneratorInput<int> type{ "type" };

  dt::RGB
  operator() (dt::RGB rgb) const
  {
    const Expr video = type == DT_COLORSPACE_REC709;
    const Expr adobe = type == DT_COLORSPACE_ADOBERGB;
    const Expr offset = select (video, .099f, adobe, 0.f, .055f);
    const Expr gamma = select (video, 1.f / .45f, adobe, 2.19921875f, 2.4f);
    const Expr knee = select (video, .081f, adobe, 0.f, .04045f);
    const Expr slope = select (video, 1.f / 4.5f, 1.f / 12.92f);
    // colorin.c:1961-1975 fits the exponent through white and three anchors
    Expr fit = 0.f;
    for (float x : { .7f, .8f, .9f })
      fit += log ((x + offset) / (1.f + offset)) / log (Expr (x));
    for (auto &v : rgb)
      {
        const Expr x = max (v, 0.f);
        const Expr base = select (x < 1.f, (x + offset) / (1.f + offset), x);
        v = select (x < knee, slope * x,
                    pow (base, select (x < 1.f, gamma, gamma * fit / 3.f)));
      }
    return rgb;
  }
};

struct FrameTransfer
{
  GeneratorInput<float> headroom{ "headroom" };
  GeneratorInput<int> srgb{ "srgb" };

  dt::RGB
  operator() (dt::RGB rgb) const
  {
    for (auto &v : rgb)
      {
        v = select (headroom > 0.f, clamp (v, 0.f, headroom), v);
        v = select (srgb > 0, dt::encode_srgb (v), srgb < 0,
                    dt::decode_srgb (v), v);
      }
    return rgb;
  }
};

template <typename Decode, typename Encode>
class Convert : public Generator<Convert<Decode, Encode>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float[9]> matrix{ "matrix" };
  Decode decode;
  Encode encode;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const dt::RGB v = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    const auto decoded = decode (v);
    auto result = encode (dt::transform (matrix, decoded));
    // the working matrices preserve the neutral axis. a rounding residual
    // in a* or b* would assign an arbitrary hue to a neutral sample
    if constexpr (std::is_same_v<Decode, dt::LinearRGB>
                  && std::is_same_v<Encode, ToLab>)
      {
        const Expr neutral = v[0] == v[1] && v[1] == v[2];
        result[1] = select (neutral, 0.f, result[1]);
        result[2] = select (neutral, 0.f, result[2]);
      }
    if constexpr (std::is_same_v<Decode, FromLab>
                  && std::is_same_v<Encode, dt::LinearRGB>)
      {
        const Expr neutral = v[1] == 0.f && v[2] == 0.f;
        for (auto &lane : result)
          lane = select (neutral, decoded[1], lane);
      }
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (x, y, 3) });
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};

class DisplayGamut : public Generator<DisplayGamut>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> matrix{ "matrix" };
  Output<Buffer<int, 0>> count{ "count" };

  void
  generate ()
  {
    Var x, y, c;
    const auto rgb = dt::transform (
        matrix, { input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    // exclude rounding and near-black shades as in develop/frame.c:270-272
    const Expr top = max (rgb[0], rgb[1], rgb[2]);
    Func outside;
    outside (x, y, c)
        = cast<int> (top > .01f && min (rgb[0], rgb[1], rgb[2]) < -.02f * top);
    dt::interleaved_rgba (input);
    count () = dt::sum_channels (get_target (), input, outside, 1) (0);
    if (get_target ().has_gpu_feature ())
      count.gpu_single_thread ();
  }
};

using SDRToRGB = Convert<SDRInput, dt::LinearRGB>;
using FrameRGB = Convert<dt::LinearRGB, FrameTransfer>;
using RGBToLab = Convert<dt::LinearRGB, ToLab>;
using LabToRGB = Convert<FromLab, dt::LinearRGB>;
using HDRToLab = Convert<dt::HDRTransfer<true>, ToLab>;
using LabToHDR = Convert<FromLab, dt::HDRTransfer<false>>;
using TRCToLab = Convert<dt::ProfileCurves<true>, ToLab>;
using LabToTRC = Convert<FromLab, dt::ProfileCurves<false>>;
using HDRToHDR = Convert<dt::HDRTransfer<true>, dt::HDRTransfer<false>>;
using TRCToHDR = Convert<dt::ProfileCurves<true>, dt::HDRTransfer<false>>;
using HDRToTRC = Convert<dt::HDRTransfer<true>, dt::ProfileCurves<false>>;
using TRCToTRC = Convert<dt::ProfileCurves<true>, dt::ProfileCurves<false>>;
}

HALIDE_REGISTER_GENERATOR (SDRToRGB, dt_sdr_to_rgb)
HALIDE_REGISTER_GENERATOR (FrameRGB, dt_frame_rgb)
HALIDE_REGISTER_GENERATOR (DisplayGamut, dt_display_gamut)
HALIDE_REGISTER_GENERATOR (RGBToLab, dt_rgb_to_lab)
HALIDE_REGISTER_GENERATOR (LabToRGB, dt_lab_to_rgb)
HALIDE_REGISTER_GENERATOR (HDRToLab, dt_hdr_to_lab)
HALIDE_REGISTER_GENERATOR (LabToHDR, dt_lab_to_hdr)
HALIDE_REGISTER_GENERATOR (TRCToLab, dt_trc_to_lab)
HALIDE_REGISTER_GENERATOR (LabToTRC, dt_lab_to_trc)
HALIDE_REGISTER_GENERATOR (HDRToHDR, dt_hdr_to_hdr)
HALIDE_REGISTER_GENERATOR (TRCToHDR, dt_trc_to_hdr)
HALIDE_REGISTER_GENERATOR (HDRToTRC, dt_hdr_to_trc)
HALIDE_REGISTER_GENERATOR (TRCToTRC, dt_trc_to_trc)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
