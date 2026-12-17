/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "blend_color.h"
#include "pointwise.h"
#include "reduction.h"
#include "transfer.h"

#include <cmath>
#include <type_traits>

namespace
{
using namespace Halide;
using dt::RGB;

struct RgbBins
{
  RGB operator()(const RGB &v, Expr last) const
  {
    return { last * v[0], last * v[1], last * v[2] };
  }
};

// automatic levels uses discrete percentiles, so round the scale before multiplying
Expr _lightness_bin(Expr l, Expr last)
{
  return strict_float(last / 100.f) * l;
}

struct LabBins
{
  RGB operator()(const RGB &v, Expr last) const
  {
    return { _lightness_bin(v[0], last), (last / 256.f) * (v[1] + 128.f), (last / 256.f) * (v[2] + 128.f) };
  }
};

struct LchBins
{
  RGB operator()(const RGB &v, Expr last) const
  {
    const RGB lch = dt::blend_lch(v);
    return { _lightness_bin(lch[0], last), (last / (128.f * std::sqrt(2.f))) * lch[1], last * lch[2] };
  }
};

template<typename Decode>
struct GreyBins
{
  GeneratorInput<float[9]> matrix{ "matrix" };
  Decode decode;

  RGB operator()(const RGB &v, Expr last) const
  {
    RGB result;
    for(int c = 0; c < 3; c++)
    {
      // each channel supplies its own neutral RGB triplet
      const RGB linear = decode({ v[c], v[c], v[c] });
      result[c] = last * (dt::xyz_to_lab(dt::transform(matrix, linear))[0] * .01f);
    }
    return result;
  }
};

struct RawBins {};

template<typename Bins>
class Histogram : public Generator<Histogram<Bins>>
{
  static constexpr bool raw = std::is_same_v<Bins, RawBins>;

public:
  GeneratorInput<Buffer<std::conditional_t<raw, uint16_t, float>, 3>> input{ "input" };
  Bins bins;
  GeneratorOutput<Buffer<uint32_t, 2>> output{ "output" };

  void generate()
  {
    constexpr int stride = raw ? 1 : 4;
    Var c, i;
    RDom r(input.dim(0).min(), input.dim(0).extent(), input.dim(1).min(), input.dim(1).extent(),
           0, raw ? 1 : 3);
    const Expr last = output.dim(1).extent() - 1;
    Expr index;
    if constexpr(raw)
    {
      input.dim(2).set_bounds(0, 1);
      index = min(cast<int>(input(r.x, r.y, 0)), last);
    }
    else
    {
      dt::interleaved_rgba(input);
      const RGB values = bins({ input(r.x, r.y, 0), input(r.x, r.y, 1), input(r.x, r.y, 2) },
                              cast<float>(last));
      const Expr value = mux(r.z, { values[0], values[1], values[2] });
      index = clamp(saturating_cast<int>(value), 0, last);
    }

    output.dim(0).set_bounds(0, stride);
    output.dim(1).set_min(0);
    output(c, i) = cast<uint32_t>(0);
    output(r.z, index) += cast<uint32_t>(1);
    output.bound(c, 0, stride).unroll(c);
    output.update().reorder(r.z, r.x, r.y).unroll(r.z);
    if(this->get_target().has_gpu_feature())
      dt::schedule_histogram(this->get_target(), output, i, r);
    else
    {
      Var stripe;
      RVar yo, yi;
      Func partial = output.update().split(r.y, yo, yi, 64, TailStrategy::GuardWithIf).rfactor(yo, stripe);
      partial.compute_root().parallel(stripe);
      partial.update().parallel(stripe);
      output.update().reorder(c, i, yo);
    }
  }
};
}

HALIDE_REGISTER_GENERATOR(Histogram<RawBins>, dt_histogram_raw)
HALIDE_REGISTER_GENERATOR(Histogram<RgbBins>, dt_histogram_rgb)
HALIDE_REGISTER_GENERATOR(Histogram<LabBins>, dt_histogram_lab)
HALIDE_REGISTER_GENERATOR(Histogram<LchBins>, dt_histogram_lch)
HALIDE_REGISTER_GENERATOR(Histogram<GreyBins<dt::LinearRGB>>, dt_histogram_grey)
HALIDE_REGISTER_GENERATOR(Histogram<GreyBins<dt::ProfileCurves<true>>>, dt_histogram_grey_trc)
HALIDE_REGISTER_GENERATOR(Histogram<GreyBins<dt::HDRTransfer<true>>>, dt_histogram_grey_hdr)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
