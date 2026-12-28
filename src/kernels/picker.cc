/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "blend_color.h"
#include "bspline.h"
#include "cfa.h"
#include "jzazbz.h"
#include "pointwise.h"
#include "transfer.h"

#include <cfloat>
#include <type_traits>

namespace
{
using namespace Halide;
using dt::RGB;

class PickerLabels : public Generator<PickerLabels>
{
public:
  Input<Buffer<float, 2>> statistics{ "statistics" };
  Output<Buffer<float, 2>> labels{ "labels" };
  void
  generate ()
  {
    Var channel, index;
    const RGB rgb{ statistics (0, index), statistics (1, index),
                   statistics (2, index) };
    const RGB lab{ statistics (3, index), statistics (4, index),
                   statistics (5, index) };
    const auto hsl = dt::blend_hsl (rgb), hsv = dt::rgb_to_hsv (rgb),
               lch = dt::blend_lch (lab);
    labels (channel, index) = mux (
        channel, { hsl[0] * 360, hsl[1] * 100, hsl[2] * 100, hsv[0] * 360,
                   hsv[1] * 100, hsv[2] * 100, lch[0], lch[1], lch[2] * 360 });
    labels.bound (channel, 0, 9).bound (index, 0, 3).unroll (channel);
  }
};

class PickerBlur : public Generator<PickerBlur>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // repeat the image edge, not the selection edge. Lab a and b can be
    // negative
    const Func src = BoundaryConditions::repeat_edge (input);
    Func vertical;
    vertical (x, y, c) = dt::binomial5 (src, x, y, c, 0, 1);
    output (x, y, c) = dt::binomial5 (vertical, x, y, c, 1, 0);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

struct Values
{
};
struct Device
{
  GeneratorInput<int> channels{ "channels" };
};
struct Hsl
{
  RGB
  operator() (const RGB &v) const
  {
    return dt::blend_hsl (v);
  }
};
struct Lch
{
  RGB
  operator() (const RGB &v) const
  {
    return dt::blend_lch (v);
  }
};

template <typename Decode> struct Jz
{
  GeneratorInput<float[9]> matrix{ "matrix" };
  Decode decode;

  RGB
  operator() (const RGB &v) const
  {
    return dt::xyz_to_jzczhz (
        dt::xyz_d50_to_d65 (dt::transform (matrix, decode (v))));
  }
};

struct LabJz
{
  RGB
  operator() (const RGB &v) const
  {
    return dt::xyz_to_jzczhz (dt::xyz_d50_to_d65 (dt::lab_to_xyz (v)));
  }
};

template <typename Space, bool Summary = false>
class Picker : public Generator<Picker<Space, Summary>>
{
public:
  static constexpr bool device = std::is_same_v<Space, Device>;
  using Sample = std::conditional_t<device, uint16_t, float>;
  GeneratorInput<Buffer<Sample, 3>> input{ "input" };
  GeneratorInput<int> left{ "left" }, width{ "width" };
  Space space;
  GeneratorOutput<Buffer<float, Summary ? 2 : 3>> output{ "output" };

  void
  generate ()
  {
    Var c, k, y;
    RDom x (left, width);
    Expr value, valid = cast<bool> (true);
    if constexpr (std::is_same_v<Space, dt::Sensor>)
      {
        input.dim (2).set_bounds (0, 1);
        value = input (x, y, 0);
        valid = space.color (x, y) == c;
      }
    else
      {
        dt::interleaved_rgba (input);
        if constexpr (std::is_same_v<Space, Values>)
          value = input (x, y, c);
        else if constexpr (device)
          value = select (c < space.channels,
                          cast<float> (input (x, y, c)) / 65535.f, 0.f);
        else
          {
            const RGB v = space (
                { input (x, y, 0), input (x, y, 1), input (x, y, 2) });
            // blend pickers use a half-turn shift to measure ranges spanning
            // the hue seam
            value = mux (c, { v[0], v[1], v[2],
                              select (v[2] < .5f, v[2] + .5f, v[2] - .5f) });
          }
      }

    Func row;
    row (c, y) = Tuple (0.f, FLT_MAX, -FLT_MAX, 0.f);
    row (c, y) = Tuple (row (c, y)[0] + select (valid, value, 0.f),
                        min (row (c, y)[1], select (valid, value, FLT_MAX)),
                        max (row (c, y)[2], select (valid, value, -FLT_MAX)),
                        row (c, y)[3] + select (valid, 1.f, 0.f));
    if constexpr (Summary)
      {
        // CMYK needs K. RGB and Lab observations exclude the padding lane
        constexpr int channels = device ? 4 : 3;
        RDom lines (input.dim (1).min (), input.dim (1).extent ());
        Func total;
        total (c) = Tuple (0.f, FLT_MAX, -FLT_MAX);
        total (c) = Tuple (total (c)[0] + row (c, lines)[0],
                           min (total (c)[1], row (c, lines)[1]),
                           max (total (c)[2], row (c, lines)[2]));
        const Expr mean
            = total (c)[0] / cast<float> (width * input.dim (1).extent ());
        output (c, k) = mux (k, { mean, total (c)[1], total (c)[2] });
        output.dim (0).set_bounds (0, channels);
        output.dim (1).set_bounds (0, 3);
        output.bound (c, 0, channels).bound (k, 0, 3).unroll (c).unroll (k);
        row.compute_root ().bound (c, 0, channels).unroll (c);
        row.update ().reorder (c, x, y).unroll (c);
        total.compute_root ().bound (c, 0, channels).unroll (c);
        total.update ().reorder (c, lines).unroll (c);
        if (this->get_target ().has_gpu_feature ())
          {
            Var yi;
            row.gpu_tile (y, yi, 64, TailStrategy::GuardWithIf);
            row.update ().gpu_tile (y, yi, 64, TailStrategy::GuardWithIf);
            total.gpu_single_thread ();
            total.update ().gpu_single_thread ();
            output.gpu_single_thread ();
          }
        else
          {
            row.parallel (y);
            row.update ().parallel (y);
          }
      }
    else
      {
        output (c, k, y) = mux (
            k, { row (c, y)[0], row (c, y)[1], row (c, y)[2], row (c, y)[3] });
        output.dim (0).set_bounds (0, 4);
        output.dim (1).set_bounds (0, 4);
        output.bound (c, 0, 4).bound (k, 0, 4).unroll (c).unroll (k);
        Var yi;
        if (this->get_target ().has_gpu_feature ())
          output.gpu_tile (y, yi, 64, TailStrategy::GuardWithIf);
        else
          output.parallel (y);
        row.compute_at (output,
                        this->get_target ().has_gpu_feature () ? yi : y)
            .bound (c, 0, 4)
            .unroll (c);
        row.update ().reorder (c, x).unroll (c);
      }
  }
};
}

using PickerSummary = Picker<Values, true>;
using LchSummary = Picker<Lch, true>;
using DeviceSummary = Picker<Device, true>;
HALIDE_REGISTER_GENERATOR (PickerLabels, dt_picker_labels)
HALIDE_REGISTER_GENERATOR (DeviceSummary, dt_device_summary)
HALIDE_REGISTER_GENERATOR (PickerSummary, dt_picker_summary)
HALIDE_REGISTER_GENERATOR (LchSummary, dt_picker_lch_summary)
HALIDE_REGISTER_GENERATOR (PickerBlur, dt_picker_blur)
HALIDE_REGISTER_GENERATOR (Picker<Values>, dt_picker_values)
HALIDE_REGISTER_GENERATOR (Picker<Hsl>, dt_picker_hsl)
HALIDE_REGISTER_GENERATOR (Picker<Lch>, dt_picker_lch)
HALIDE_REGISTER_GENERATOR (Picker<dt::Sensor>, dt_picker_mosaic)
HALIDE_REGISTER_GENERATOR (Picker<Jz<dt::LinearRGB>>, dt_picker_jz)
HALIDE_REGISTER_GENERATOR (Picker<Jz<dt::ProfileCurves<true>>>,
                           dt_picker_jz_trc)
HALIDE_REGISTER_GENERATOR (Picker<LabJz>, dt_picker_jz_lab)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
