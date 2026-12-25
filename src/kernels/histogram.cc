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
  RGB
  operator() (const RGB &v, Expr last) const
  {
    return { last * v[0], last * v[1], last * v[2] };
  }
};

struct LabBins
{
  RGB
  operator() (const RGB &v, Expr last) const
  {
    return { dt::lightness_bin (v[0], last), (last / 256.f) * (v[1] + 128.f),
             (last / 256.f) * (v[2] + 128.f) };
  }
};

struct LchBins
{
  RGB
  operator() (const RGB &v, Expr last) const
  {
    const RGB lch = dt::blend_lch (v);
    return { dt::lightness_bin (lch[0], last),
             (last / (128.f * std::sqrt (2.f))) * lch[1], last * lch[2] };
  }
};

template <typename Decode> struct GreyBins
{
  GeneratorInput<float[9]> matrix{ "matrix" };
  Decode decode;

  RGB
  operator() (const RGB &v, Expr last) const
  {
    RGB result;
    for (int c = 0; c < 3; c++)
      {
        // each channel supplies its own neutral RGB triplet
        const RGB linear = decode ({ v[c], v[c], v[c] });
        result[c]
            = last
              * (dt::xyz_to_lab (dt::transform (matrix, linear))[0] * .01f);
      }
    return result;
  }
};

// the codes of a sensor
struct RawBins
{
  using sample = uint16_t;

  Expr
  operator() (const Expr &v, const Expr &last) const
  {
    return min (cast<int> (v), last);
  }
};

// a floating sensor has no codes. its samples count as if they had been
// rounded to some
struct FloatBins
{
  using sample = float;
  GeneratorInput<float> scale{ "scale" };

  Expr
  operator() (const Expr &v, const Expr &last) const
  {
    // a sample that is not a number fails the comparison
    const Expr code = v * scale;
    const Expr bin
        = select (code > 0.f, min (round (code), cast<float> (last)), 0.f);
    return clamp (cast<int> (bin), 0, last);
  }
};

static Expr
_index (const RGB &values, Expr channel, Expr last)
{
  const Expr value = mux (channel, { values[0], values[1], values[2] });
  return clamp (saturating_cast<int> (value), 0, last);
}

template <typename Bins> class Histogram : public Generator<Histogram<Bins>>
{
  static constexpr bool raw = requires { typename Bins::sample; };
  static auto
  _sample ()
  {
    if constexpr (raw)
      return typename Bins::sample{};
    else
      return float{};
  }

public:
  GeneratorInput<Buffer<decltype (_sample ()), 3>> input{ "input" };
  Bins bins;
  GeneratorOutput<Buffer<uint32_t, 2>> output{ "output" };

  void
  generate ()
  {
    constexpr int stride = raw ? 1 : 4;
    Var c, i;
    RDom r (input.dim (0).min (), input.dim (0).extent (),
            input.dim (1).min (), input.dim (1).extent (), 0, raw ? 1 : 3);
    const Expr last = output.dim (1).extent () - 1;
    Expr index;
    if constexpr (raw)
      {
        input.dim (2).set_bounds (0, 1);
        index = bins (input (r.x, r.y, 0), last);
      }
    else
      {
        dt::interleaved_rgba (input);
        const RGB values = bins (
            { input (r.x, r.y, 0), input (r.x, r.y, 1), input (r.x, r.y, 2) },
            cast<float> (last));
        index = _index (values, r.z, last);
      }

    output.dim (0).set_bounds (0, stride);
    output.dim (1).set_min (0);
    output (c, i) = cast<uint32_t> (0);
    output (r.z, index) += cast<uint32_t> (1);
    output.bound (c, 0, stride).unroll (c);
    output.update ().reorder (r.z, r.x, r.y).unroll (r.z);
    if (this->get_target ().has_gpu_feature ())
      dt::schedule_histogram (this->get_target (), output, i, r);
    else
      {
        Var stripe;
        RVar yo, yi;
        Func partial = output.update ()
                           .split (r.y, yo, yi, 64, TailStrategy::GuardWithIf)
                           .rfactor (yo, stripe);
        partial.compute_root ().parallel (stripe);
        partial.update ().parallel (stripe);
        output.update ().reorder (c, i, yo);
      }
  }
};

class RawQuantile : public Generator<RawQuantile>
{
public:
  Input<Buffer<uint32_t, 2>> counts{ "counts" };
  Input<uint32_t> rank{ "rank" };
  Output<Buffer<int, 1>> output{ "output" };

  void
  generate ()
  {
    // the selected code is the number of bins strictly below the requested
    // rank
    Func scan;
    RDom r (0, 65535);
    counts.dim (0).set_bounds (0, 1);
    counts.dim (1).set_bounds (0, 65536);
    scan () = Tuple (cast<uint32_t> (0), 0);
    const Expr total = scan ()[0] + counts (0, r);
    scan () = Tuple (total, scan ()[1] + select (total < rank, 1, 0));
    scan.compute_root ();
    Var i;
    output (i) = scan ()[1];
    output.dim (0).set_bounds (0, 1);
    if (get_target ().has_gpu_feature ())
      {
        scan.gpu_single_thread ();
        scan.update ().gpu_single_thread ();
        output.gpu_single_thread ();
      }
  }
};

template <typename Bins> class Waveform : public Generator<Waveform<Bins>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorOutput<Buffer<uint32_t, 3>> output{ "output" };

  void
  generate ()
  {
    Var c, i, x;
    RDom r (input.dim (1).min (), input.dim (1).extent (), 0, 3);
    dt::interleaved_rgba (input);
    const Expr last = output.dim (1).extent () - 1;
    const RGB values
        = Bins{}({ input (x, r.x, 0), input (x, r.x, 1), input (x, r.x, 2) },
                 cast<float> (last));
    output.dim (0).set_bounds (0, 4);
    output.dim (1).set_min (0);
    output (c, i, x) = cast<uint32_t> (0);
    output (r.y, _index (values, r.y, last), x) += cast<uint32_t> (1);
    output.bound (c, 0, 4).unroll (c);
    output.update ().reorder (r.y, r.x, x).unroll (r.y);
    if (this->get_target ().has_gpu_feature ())
      {
        Var xi;
        output.gpu_tile (x, xi, 64, TailStrategy::GuardWithIf);
        output.update ().gpu_tile (x, xi, 64, TailStrategy::GuardWithIf);
      }
    else
      {
        output.parallel (x);
        output.update ().parallel (x);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (RawQuantile, dt_raw_quantile)
HALIDE_REGISTER_GENERATOR (Waveform<RgbBins>, dt_waveform_rgb)
HALIDE_REGISTER_GENERATOR (Waveform<LabBins>, dt_waveform_lab)
HALIDE_REGISTER_GENERATOR (Histogram<RawBins>, dt_histogram_raw)
HALIDE_REGISTER_GENERATOR (Histogram<FloatBins>, dt_histogram_raw_float)
HALIDE_REGISTER_GENERATOR (Histogram<RgbBins>, dt_histogram_rgb)
HALIDE_REGISTER_GENERATOR (Histogram<LabBins>, dt_histogram_lab)
HALIDE_REGISTER_GENERATOR (Histogram<LchBins>, dt_histogram_lch)
HALIDE_REGISTER_GENERATOR (Histogram<GreyBins<dt::LinearRGB>>,
                           dt_histogram_grey)
HALIDE_REGISTER_GENERATOR (Histogram<GreyBins<dt::ProfileCurves<true>>>,
                           dt_histogram_grey_trc)
HALIDE_REGISTER_GENERATOR (Histogram<GreyBins<dt::HDRTransfer<true>>>,
                           dt_histogram_grey_hdr)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
