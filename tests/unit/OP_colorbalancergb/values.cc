/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colorbalancergb/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>

using namespace dt;
using namespace dt::ops;
using rgb = std::array<float, 3>;

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (1024 * 1024);
  const auto &spec = operation (colorbalancergb_settings::name);
  if (spec.presets.size () != 4 || spec.fields.size () != 33
      || defaults (spec.name).as<colorbalancergb_settings> ()
             != colorbalancergb_settings{})
    return 1;
  edit e{};
  for (const auto &entry : spec.presets)
    {
      const auto settings = preset (spec.name, entry);
      e.stack = { { instance_id{ 1 }, settings } };
      if (*decode_edit (encode_edit (cases::valid (e))) != e)
        return 2;
    }
  constexpr std::array samples{
    rgb{ 1, .04, .01 },  rgb{ .03, .75, .09 },
    rgb{ .06, .2, 1.4 }, rgb{ .1845, .1845, .1845 },
    rgb{ 0, 0, 0 },      rgb{ -.1, .01, .3 },
    rgb{ 1, 1, 1 },      rgb{ 3, 1, 2 }
  };
  auto input = image_buffer::allocate (
      { -5, 3, 24, 1 }, { color_model::rgb, channel_role::alpha });
  for (int i = 0; i < 24; ++i)
    for (int c = 0; c < 4; ++c)
      input (i - 5, 3, c) = c == 3 ? .6f : samples[i % 8][c];

  // src/iop/colorbalancergb.c:579 at 568e41788a, supplied with linear RGB
  // swatches in each working space and the settings below
  constexpr std::array reference{
    std::array{ rgb{ 1.00291526, 0.0467110351, 0.0149254594 },
                rgb{ 0.029996682, 0.750005007, 0.0900002643 },
                rgb{ 0.0599786788, 0.20001477, 1.39999056 },
                rgb{ 0.184506163, 0.184500009, 0.184497297 }, rgb{ 0, 0, 0 },
                rgb{ 0.000915196724, 0.0116052134, 0.296998382 },
                rgb{ 0.99995774, 1.00000679, 0.99999702 },
                rgb{ 3.00012326, 0.999940515, 2.00003052 } },
    std::array{ rgb{ 0.596379399, 0.152256295, 0 },
                rgb{ 0, 0.878730178, 0.483435541 },
                rgb{ 0.34717381, 0, 0.652621686 },
                rgb{ 0.258662045, 0.188453823, 0.154966384 },
                rgb{ 0.0445507392, 0.000979713863, 0.0124144955 },
                rgb{ 0.105601519, 0.000157299233, 0.0952109993 },
                rgb{ 0.933972299, 0.896128535, 0.884000123 },
                rgb{ 2.77199483, 0.432072669, 0.768386483 } },
    std::array{ rgb{ 0.963604867, 0.0544167459, 0.0227129776 },
                rgb{ 0.0497568473, 0.749061406, 0.108733341 },
                rgb{ 0.0603659302, 0.200186118, 1.39820218 },
                rgb{ 0.184512019, 0.184498519, 0.184498549 }, rgb{ 0, 0, 0 },
                rgb{ 0.00289989705, 0.0121728452, 0.269732505 },
                rgb{ 1.00003612, 0.99997741, 1.00000107 },
                rgb{ 3.00002789, 0.999987781, 2.00000572 } },
    std::array{ rgb{ 0.714610815, 0.169515222, 0.00156311854 },
                rgb{ 0, 0.759559333, 0.468329966 },
                rgb{ 0.677299619, 0.0114644822, 1.19434929 },
                rgb{ 0.272143424, 0.200731903, 0.166119426 },
                rgb{ 0.00124345184, 0, 4.41823759e-05 },
                rgb{ 0.0975012183, 0, 0.0877546892 },
                rgb{ 0.934129775, 0.896934927, 0.88516134 },
                rgb{ 3.27786922, 0.655031502, 1.03694463 } },
    std::array{ rgb{ 1.00579548, 0.0491028577, 0.0163238682 },
                rgb{ 0.0300132707, 0.74998486, 0.0900019035 },
                rgb{ 0.0600023195, 0.20000872, 1.40003335 },
                rgb{ 0.184503824, 0.184500396, 0.184497714 }, rgb{ 0, 0, 0 },
                rgb{ 0.00188762834, 0.0129681556, 0.293411136 },
                rgb{ 1.00000024, 0.999968171, 0.999982595 },
                rgb{ 2.99995255, 1.00002241, 1.99999559 } },
    std::array{ rgb{ 0.478840321, 0.163933426, 0 },
                rgb{ 0, 0.608112097, 0.401967257 },
                rgb{ 0.145915598, 0, 0.536385953 },
                rgb{ 0.231049329, 0.192922324, 0.159612343 },
                rgb{ 0.0242899805, 0.00109150109, 0.00844406709 },
                rgb{ 0.0555798039, 0.000441491633, 0.0833588913 },
                rgb{ 0.919333935, 0.898593068, 0.885874629 },
                rgb{ 2.05808687, 0.285986781, 0.324870944 } },
    std::array{ rgb{ 0.96375674, 0.063782759, 0.027251048 },
                rgb{ 0.0478162691, 0.752934515, 0.108832575 },
                rgb{ 0.0607323237, 0.200285375, 1.39591134 },
                rgb{ 0.184506997, 0.184499547, 0.184498787 }, rgb{ 0, 0, 0 },
                rgb{ 0.00326264929, 0.0122427447, 0.261047333 },
                rgb{ 1.0000155, 0.999981582, 0.999999523 },
                rgb{ 2.99993014, 1.00004113, 2.00000048 } },
    std::array{ rgb{ 0.648224533, 0.212316245, 0.00496214302 },
                rgb{ 0, 0.768957436, 0.565110624 },
                rgb{ 0.4175089, 0.0242074765, 1.30993199 },
                rgb{ 0.244036794, 0.205273226, 0.170904368 },
                rgb{ 0.000980240526, 4.49781328e-06, 6.45958016e-06 },
                rgb{ 0.0598131232, 0, 0.090969041 },
                rgb{ 0.919762313, 0.899371028, 0.887001216 },
                rgb{ 2.8909564, 0.667536914, 0.68683517 } },
  };
  int row = 0;
  float error = 0;
  for (const auto space :
       { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020 })
    for (const auto mode :
         { saturation_formula::jzazbz, saturation_formula::ucs })
      for (const bool adjusted : { false, true })
        {
          colorbalancergb_settings p;
          if (adjusted)
            p = { .hue_angle = 24,
                  .chroma_global = .15f,
                  .saturation_global = .25f,
                  .brilliance_midtones = .1f,
                  .global_H = 25,
                  .global_C = .003f,
                  .shadows_H = 70,
                  .shadows_C = .1f,
                  .highlights_Y = -.1f,
                  .midtones_Y = .07f };
          p.formula = mode;
          auto context = cases::context_of (input, {}, space);
          const auto op = present (bind_operation (p));
          const auto rendered
              = run_operation (input, op, context, device, budget);
          if (rendered.stats.target != device)
            return 3;
          const auto &out = rendered.pixels;
          auto small = image_buffer::allocate (input.bounds (),
                                               input.format (), { .5 });
          for (int i = 0; i < 24; ++i)
            for (int c = 0; c < 4; ++c)
              small (i - 5, 3, c) = input (i - 5, 3, c);
          const auto half
              = run_operation (small, op, cases::context_of (small, {}, space),
                               device, budget)
                    .pixels;
          for (int i = 0; i < 24; ++i)
            {
              if (out (i - 5, 3, 3) != .6f)
                return 4;
              for (int c = 0; c < 3; ++c)
                {
                  const auto delta = std::abs (out (i - 5, 3, c)
                                               - reference[row][i % 8][c]);
                  if (!(delta <= .001f)
                      || out (i - 5, 3, c) != half (i - 5, 3, c))
                    {
                      std::fprintf (
                          stderr, "row %d swatch %d, %d: %.7g vs %.7g\n", row,
                          i, c, out (i - 5, 3, c), reference[row][i % 8][c]);
                      return 6;
                    }
                  error = std::max (error, delta);
                }
            }
          for (int m = 1; m <= 3; ++m)
            {
              const colorbalancergb_view view{ .mask = m,
                                               .size = 2,
                                               .first = { .3f, .4f, .5f },
                                               .second = { .7f, .8f, .9f } };
              const typed_settings fields (view);
              context.view = &fields;
              const auto mask
                  = run_operation (input, op, context, device, budget).pixels;
              const float shadow = 1.f / (1.f + std::exp (-4.f));
              const float mid = 8
                                * std::exp (-2 * std::pow (.1845f, .82024116f))
                                * std::pow (shadow * (1 - shadow), 2);
              const float opacity = m == 1   ? shadow
                                    : m == 2 ? mid
                                             : 1 - shadow;
              for (int c = 0; c < 3; ++c)
                if (!(std::abs (mask (-1, 3, c)
                                - std::lerp (view.second[c], out (-1, 3, c),
                                             opacity))
                          < .0001f
                      && mask (-1, 3, 3) == .6f))
                  return 5;
            }
          ++row;
        }
  std::fprintf (stderr, "max error %.8g\n", error);
  for (auto formula : { saturation_formula::jzazbz, saturation_formula::ucs })
    {
      const colorbalancergb_settings extreme{ .chroma_global = .5f,
                                              .midtones_Y = -1,
                                              .mask_gray_fulcrum = 0,
                                              .white_fulcrum = -1.3565559f,
                                              .gray_fulcrum = 0,
                                              .formula = formula };
      const auto result = cases::apply (extreme, input, device, budget).pixels;
      for (int i = 0; i < 24; ++i)
        for (int c = 0; c < 3; ++c)
          if (!std::isfinite (result (i - 5, 3, c)))
            return 7;
    }
  constexpr float gray = 3.1095262f;
  constexpr std::array bright{ rgb{ 1, 1, 1 }, rgb{ gray, gray, gray },
                               rgb{ .7523752f, .0050776624f, .33909872f } };
  for (int i = 0; i < 3; ++i)
    for (int c = 0; c < 3; ++c)
      input (i - 5, 3, c) = bright[i][c];
  const auto context
      = cases::context_of (input, {}, DT_COLORSPACE_LIN_REC2020);
  const colorbalancergb_settings power{ .midtones_Y = -.92855537f };
  const auto grays = run_operation (input, present (bind_operation (power)),
                                    context, device, budget)
                         .pixels;
  const float ratio = std::pow (gray, 1.f / (1.f + power.midtones_Y));
  for (int c = 0; c < 3; ++c)
    if (!(std::abs (grays (-4, 3, c) / grays (-5, 3, c) / ratio - 1.f)
          < .0004f))
      return 9;

  // clipping green to zero and raising it to a negative power reaches
  // the UCS luminance ceiling, independent of the original intensity
  const colorbalancergb_settings edge{ .chroma_global = .5f,
                                       .midtones_C = .759149f };
  const auto clipped = run_operation (input, present (bind_operation (edge)),
                                      context, device, budget)
                           .pixels;
  if (!(clipped (-3, 3, 1) > 1e7f))
    return 10;
  if (valid_operation (colorbalancergb_settings{ .global_H = 361 })
      || valid_operation (colorbalancergb_settings{ .midtones_C = -.1f }))
    return 8;
}
