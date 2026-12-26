/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "blend_color.h"
#include "ir/blend_mode.h"
#include "jzazbz.h"
#include "pointwise.h"
#include "rgb_norms.h"

namespace
{
using namespace Halide;
using dt::RGB;
using Channels = std::array<Expr, DEVELOP_BLENDIF_SIZE>;
using Image = GeneratorInput<Buffer<float, 3>>;

RGB
_pixel (const Image &image, Var x, Var y)
{
  return { image (x, y, 0), image (x, y, 1), image (x, y, 2) };
}

void
_schedule_plane (const Target &target,
                 GeneratorOutput<Buffer<float, 3>> &plane, Var x, Var y, Var c)
{
  plane.dim (2).set_bounds (0, 1).set_stride (1);
  plane.bound (c, 0, 1).reorder (c, x, y).unroll (c);
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      plane.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    plane
        .vectorize (x, target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}

class Fill : public Generator<Fill>
{
public:
  Input<float> value{ "value" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c) = value;
    _schedule_plane (get_target (), output, x, y, c);
  }
};

class Threshold : public Generator<Threshold>
{
public:
  Image source{ "source" };
  Input<int> channel{ "channel" };
  Input<float> minimum{ "minimum" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr value = mux (
        channel, { source (x, y, 0), source (x, y, 1), source (x, y, 2) });
    output (x, y, c) = select (value >= minimum, 1.f, 0.f);
    dt::interleaved_rgba (source);
    _schedule_plane (get_target (), output, x, y, c);
  }
};

class Opacity : public Generator<Opacity>
{
public:
  Image drawn{ "drawn" };
  Input<float> opacity{ "opacity" };
  Input<int> invert{ "invert" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr t = drawn (x, y, 0);
    output (x, y, c) = opacity * select (invert != 0, 1.f - t, t);
    drawn.dim (2).set_bounds (0, 1).set_stride (1);
    _schedule_plane (get_target (), output, x, y, c);
  }
};

struct Linear
{
  RGB
  operator() (const RGB &rgb) const
  {
    return rgb;
  }
};

struct Curves
{
  GeneratorInput<Buffer<float, 1>[3]> luts{ "luts" };
  GeneratorInput<float[9]> coeff{ "coeff" };

  RGB
  operator() (const RGB &rgb) const
  {
    return dt::apply_trc (rgb, luts, coeff);
  }
};

struct Lab
{
  Channels
  operator() (const RGB &lab, Var, Var, int) const
  {
    const RGB lch = dt::blend_lch (lab);
    Channels result;
    result[DEVELOP_BLENDIF_L_in] = lab[0] / 100.f;
    result[DEVELOP_BLENDIF_A_in] = lab[1] / 256.f;
    result[DEVELOP_BLENDIF_B_in] = lab[2] / 256.f;
    result[DEVELOP_BLENDIF_C_in] = lch[1] / (128.f * 1.414213562373095f);
    result[DEVELOP_BLENDIF_h_in] = lch[2];
    return result;
  }
};

template <typename Decode> struct LabDisplay : Lab
{
  GeneratorInput<float[9]> matrix{ "matrix" };
  Decode decode;

  RGB
  display (Expr value) const
  {
    return dt::xyz_to_lab (
        dt::transform (matrix, decode ({ value, value, value })));
  }
};

Channels
_rgb (const RGB &rgb, Expr gray, const RGB &polar)
{
  Channels result;
  result[DEVELOP_BLENDIF_GRAY_in] = gray;
  result[DEVELOP_BLENDIF_RED_in] = rgb[0];
  result[DEVELOP_BLENDIF_GREEN_in] = rgb[1];
  result[DEVELOP_BLENDIF_BLUE_in] = rgb[2];
  for (int i = 0; i < 3; i++)
    result[DEVELOP_BLENDIF_H_in + i] = polar[i];
  return result;
}

template <typename Decode> struct RGBChannels
{
  GeneratorInput<float[3]> weights{ "weights" };
  GeneratorInput<float[9]> matrix{ "matrix" };
  GeneratorInput<int> scene{ "scene" };
  Decode decode;

  Channels
  operator() (const RGB &rgb, Var, Var, int) const
  {
    const RGB linear = decode (rgb);
    const RGB jch = dt::xyz_to_jzczhz (
        dt::xyz_d50_to_d65 (dt::transform (matrix, linear)));
    RGB polar = dt::blend_hsl (rgb);
    for (int i = 0; i < 3; i++)
      polar[i] = select (scene != 0, jch[i], polar[i]);
    return _rgb (rgb, dt::luminance (linear, weights), polar);
  }

  RGB
  display (Expr value) const
  {
    return { value, value, value };
  }
};

struct ICCChannels
{
  GeneratorInput<float[3]> weights{ "weights" };
  Image lab_in{ "lab_in" }, lab_out{ "lab_out" };

  Channels
  operator() (const RGB &rgb, Var x, Var y, int side) const
  {
    const RGB lab = _pixel (side ? lab_out : lab_in, x, y);
    const RGB xyz = dt::xyz_d50_to_d65 (dt::lab_to_xyz (lab));
    return _rgb (rgb, dt::luminance (rgb, weights), dt::xyz_to_jzczhz (xyz));
  }
};

template <typename Space> class Coverage : public Generator<Coverage<Space>>
{
public:
  Image input{ "input" }, processed{ "processed" }, drawn{ "drawn" };
  GeneratorInput<Buffer<float, 1>> parameters{ "parameters" };
  GeneratorInput<uint32_t> flags{ "flags" };
  GeneratorInput<int> inclusive{ "inclusive" }, invert{ "invert" };
  GeneratorInput<float> opacity{ "opacity" };
  Space space;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  Expr
  factor (Expr value, int channel) const
  {
    const int i = DEVELOP_BLENDIF_PARAMETER_ITEMS * channel;
    const Expr a = parameters (i), b = parameters (i + 1),
               c = parameters (i + 2), d = parameters (i + 3);
    const Expr f
        = select (value < a, 0.f, value < b, (value - a) * parameters (i + 4),
                  value <= c, 1.f, value < d,
                  1.f - (value - c) * parameters (i + 5), 0.f);
    const Expr bit = Expr (1u << channel);
    return select ((flags & bit) == 0, 1.f, ((flags >> 16) & bit) != 0,
                   1.f - f, f);
  }

  Expr
  response (const Image &image, Var x, Var y, int side) const
  {
    const Channels values = space (_pixel (image, x, y), x, y, side);
    Expr product = 1.f;
    for (int i = 0; i < DEVELOP_BLENDIF_SIZE; i++)
      if (values[i].defined ())
        product *= factor (values[i], side + i);
    return product;
  }

  void
  generate ()
  {
    Var x, y, c;
    const Expr t = drawn (x, y, 0);
    const Expr product
        = response (input, x, y, 0)
          * response (processed, x, y, DEVELOP_BLENDIF_GRAY_out);
    const Expr coverage = select (inclusive != 0, 1.f - t, t) * product;
    output (x, y, c)
        = opacity * select (invert != 0, 1.f - coverage, coverage);

    dt::interleaved_rgba (input);
    dt::interleaved_rgba (processed);
    drawn.dim (2).set_bounds (0, 1).set_stride (1);
    parameters.dim (0).set_bounds (0, DEVELOP_BLENDIF_PARAMETER_ITEMS
                                          * DEVELOP_BLENDIF_SIZE);
    _schedule_plane (this->get_target (), output, x, y, c);
    if constexpr (std::is_same_v<Space, ICCChannels>)
      {
        dt::interleaved_rgba (space.lab_in);
        dt::interleaved_rgba (space.lab_out);
      }
    else if constexpr (!std::is_same_v<Space, Lab>)
      output.specialize (space.scene == 0);
  }
};

template <typename Space> class Component : public Generator<Component<Space>>
{
public:
  Image source{ "source" };
  GeneratorInput<int> channel{ "channel" };
  Space space;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Channels values = space (_pixel (source, x, y), x, y, 0);
    Expr component = 0.f;
    for (int i = 0; i < DEVELOP_BLENDIF_SIZE; ++i)
      if (values[i].defined ())
        component = select (channel == i, values[i], component);
    output (x, y, c) = component;
    dt::interleaved_rgba (source);
    _schedule_plane (this->get_target (), output, x, y, c);
  }
};

template <typename Space> class Channel : public Generator<Channel<Space>>
{
public:
  Image input{ "input" }, source{ "source" }, mask{ "mask" };
  GeneratorInput<int> channel{ "channel" }, keep_alpha{ "keep_alpha" };
  GeneratorInput<float> scale{ "scale" }, offset{ "offset" };
  Space space;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Channels values = space (_pixel (source, x, y), x, y, 0);
    Expr value = 0.f;
    for (int i = 0; i < DEVELOP_BLENDIF_SIZE; i++)
      if (values[i].defined ())
        value = select (channel == i, values[i], value);
    const RGB result
        = space.display (clamp (value * scale + offset, 0.f, 1.f));
    const Expr alpha
        = select (keep_alpha != 0, input (x, y, 3), mask (x, y, 0));
    output (x, y, c) = mux (c, { result[0], result[1], result[2], alpha });

    mask.dim (2).set_bounds (0, 1).set_stride (1);
    dt::interleaved_rgba (source);
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
    if constexpr (!std::is_base_of_v<Lab, Space>)
      output.specialize (space.scene == 0);
  }
};
}

HALIDE_REGISTER_GENERATOR (Component<Lab>, dt_mask_value_lab)
HALIDE_REGISTER_GENERATOR (Component<RGBChannels<Linear>>, dt_mask_value_rgb)
HALIDE_REGISTER_GENERATOR (Fill, dt_blend_fill)
HALIDE_REGISTER_GENERATOR (Threshold, dt_blend_threshold)
HALIDE_REGISTER_GENERATOR (Opacity, dt_blend_opacity)
HALIDE_REGISTER_GENERATOR (Coverage<Lab>, dt_blend_mask_lab)
HALIDE_REGISTER_GENERATOR (Coverage<RGBChannels<Linear>>, dt_blend_mask_rgb)
HALIDE_REGISTER_GENERATOR (Coverage<RGBChannels<Curves>>,
                           dt_blend_mask_rgb_trc)
HALIDE_REGISTER_GENERATOR (Coverage<ICCChannels>, dt_blend_mask_icc)
HALIDE_REGISTER_GENERATOR (Channel<LabDisplay<Linear>>, dt_blend_channel_lab)
HALIDE_REGISTER_GENERATOR (Channel<LabDisplay<Curves>>,
                           dt_blend_channel_lab_trc)
HALIDE_REGISTER_GENERATOR (Channel<RGBChannels<Linear>>, dt_blend_channel_rgb)
HALIDE_REGISTER_GENERATOR (Channel<RGBChannels<Curves>>,
                           dt_blend_channel_rgb_trc)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
