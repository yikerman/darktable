/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_tonecurve_derive_cpu.h"
#include "kernels/tonecurve_channels.h"
#include "kernels/tonecurve_lab.h"
#include "kernels/tonecurve_rgb.h"
#include "kernels/tonecurve_xyz.h"
#include "runtime/analysis.h"
#include "runtime/operation.h"
#include "runtime/point.h"
#include "settings.h"
#include <stdexcept>

namespace dt::ops
{
namespace
{
struct tonecurve_tables
{
  using buffer = Halide::Runtime::Buffer<float>;
  using fit = std::array<float, 3>;
  std::array<std::shared_ptr<buffer>, 3> lut{};
  std::array<fit, 3> high{}, low{};

  explicit tonecurve_tables (const tonecurve_settings &p)
  {
    constexpr int bins = 65536;
    const int channels = p.space == tone_space::independent ? 3 : 1;
    for (int c = 0; c < channels; ++c)
      {
        auto &table = lut[c];
        const auto &knots = p.curves[c];
        table = std::make_shared<buffer> (bins);
        std::span samples (table->data (), bins);
        sample_curve (knots, p.methods[c], samples);
        for (auto &sample : samples)
          sample = c == 0 ? 100.f * sample : 256.f * sample - 128.f;
        if (p.space == tone_space::xyz || p.space == tone_space::rgb)
          {
            auto derived = std::make_shared<buffer> (bins);
            if (dt_hl_tonecurve_derive_cpu (table->raw_buffer (),
                                            p.space == tone_space::rgb,
                                            derived->raw_buffer ()))
              throw std::runtime_error ("tone curve derivation failed");
            table = std::move (derived);
            samples = { table->data (), bins };
          }
        high[c] = curve_fit (samples, knots.back ().x);
        if (c)
          low[c] = curve_fit (samples, knots.front ().x, true);
      }
  }
};
}

typed_settings
tonecurve_report (device_chain &chain, const image_buffer &input,
                  const tonecurve_settings &, const operation_context &)
{
  return typed_settings (input_histogram (chain, input));
}

image_buffer
tonecurve (device_chain &chain, const image_buffer &input,
           const tonecurve_settings &p, const operation_context &context)
{
  if (context.reading)
    *context.reading = tonecurve_report (chain, input, p, context);
  const auto [lut, high, low] = tonecurve_tables (p);
  const auto &f = high[0];
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  switch (p.space)
    {
    case tone_space::independent:
      chain.submit (kernels::tonecurve_channels, input, lut[0], lut[1], lut[2],
                    f[0], f[1], f[2], high[1][0], high[1][1], high[1][2],
                    high[2][0], high[2][1], high[2][2], low[1][0], low[1][1],
                    low[1][2], low[2][0], low[2][1], low[2][2], p.unbound_ab,
                    output);
      break;
    case tone_space::lab:
    case tone_space::xyz:
      chain.submit (p.space == tone_space::lab ? kernels::tonecurve_lab
                                               : kernels::tonecurve_xyz,
                    input, lut[0], f[0], f[1], f[2], output);
      break;
    case tone_space::rgb:
      {
        const auto &m = working_profile (DT_COLORSPACE_PROPHOTO_RGB).to_xyz;
        chain.submit (kernels::tonecurve_rgb, input, lut[0], f[0], f[1], f[2],
                      p.preserve_colors, m[1], m[4], m[7], output);
        break;
      }
    }
  return output;
}
}
