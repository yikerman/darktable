/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/satcurvergb/measure.h"
#include "ops/satcurvergb/settings.h"
#include "ops/satcurvergb/tool.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location where = std::source_location::current ())
{
  if (!ok)
    {
      std::fprintf (stderr, "saturation curve check failed at %u\n",
                    where.line ());
      std::abort ();
    }
}

static void
_nodes ()
{
  curve_points points{ { 0, .3 }, { 1, .7 } };
  saturation_curve tool{ points };
  _check (tool.insert (.5) == 1 && std::abs (points[1].y - .5) < 1e-6);
  _check (tool.insert (.501) == -1 && tool.nearest ({ .51, .5 }) == 1
          && tool.nearest ({ .51, .7 }) == -1);
  tool.move (1, { 1, .8 });
  _check (points[1] == knot{ .9975, .8 });
  _check (tool.nearest ({ 1, .79 }) == 1);
  tool.remove (1, true);
  _check (points[1].y == .5);
  tool.remove (0, false);
  _check (points.size () == 2 && points.front ().x == .9975);
  tool.move (0, { .7, .25 });
  _check (points.front () == knot{ 0, .25 });
  tool.remove (0, false);
  _check (points.front () == knot{ 0, .5 });
  for (int i = 1; i <= 18; ++i)
    _check (tool.insert (i / 20.) == i);
  _check (tool.insert (.95) == -1);
}

int
main (int argc, char **argv)
{
  _nodes ();
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (32 * 1024 * 1024);
  const auto &spec = operation (satcurvergb_settings::name);
  _check (spec.presets.size () == 5
          && defaults (spec.name).as<satcurvergb_settings> ()
                 == satcurvergb_settings{});
  edit e{};
  const auto save = [&] (const operation_values &values)
    {
      e.stack = { { instance_id{ 1 }, values } };
      _check (*decode_edit (encode_edit (cases::valid (e))) == e);
    };
  for (const auto &choice : spec.presets)
    save (preset (spec.name, choice));
  _check (!valid_operation (
      satcurvergb_settings{ .saturation = { { 0, 0 }, { 0, 1 } } }));
  _check (
      !valid_operation (satcurvergb_settings{ .brilliance = { { 0, .7 } } }));
  _check (!valid_operation (satcurvergb_settings{ .gf_radius = .49f }));
  _check (!valid_operation (satcurvergb_settings{ .gf_protect_width = .31f }));

  auto extremes = image_buffer::allocate (
      { -1, 1, 1, 1 }, { color_model::rgb, channel_role::alpha });
  constexpr std::array swatch{ -.5f, 0.f, 1e9f, .3f };
  for (int c = 0; c < 4; ++c)
    extremes (-1, 1, c) = swatch[c];
  const auto neutral = cases::apply (
      satcurvergb_settings{ .use_guided_filter = true, .gf_radius = .5f },
      extremes, device, budget);
  for (int c = 0; c < 4; ++c)
    _check (neutral.pixels (-1, 1, c) == swatch[c]);

  using rgb = std::array<float, 3>;
  const auto ramp = [] (int x)
    {
      const auto t = (x % 8) / 7.;
      return rgb{ float (.18 + .72 * t), float (.18 - .16 * t),
                  float (.18 - .16 * t) };
    };
  auto input = image_buffer::allocate (
      { -5, 3, 128, 8 }, { color_model::rgb, channel_role::alpha });
  auto proxy
      = image_buffer::allocate (input.bounds (), input.format (), { .5 });
  for (int y = 3; y < 11; y++)
    for (int x = 0; x < 128; x++)
      for (int c = 0; c < 4; c++)
        proxy (x - 5, y, c) = input (x - 5, y, c) = c == 3 ? .6f : ramp (x)[c];

  // 568e41788a src/iop/satcurvergb.c:765 on the first eight ramp samples
  constexpr std::array expected{
    std::array{ rgb{ 0.0965799093, 0.0965888724, 0.0965897888 },
                rgb{ 0.275245011, 0.148628995, 0.148707181 },
                rgb{ 0.522556365, 0.172483087, 0.173389301 },
                rgb{ 0.762645125, 0.163130432, 0.165612146 },
                rgb{ 0.946873486, 0.136983365, 0.140393198 },
                rgb{ 1.03371799, 0.106154263, 0.108008765 },
                rgb{ 1.01981711, 0.0792904571, 0.0766925365 },
                rgb{ 0.952517331, 0.0600958318, 0.0515208691 } },
    std::array{ rgb{ 0.0754670799, 0.0754659846, 0.0754675195 },
                rgb{ 0.242805764, 0.132854521, 0.132893518 },
                rgb{ 0.610657275, 0.19592604, 0.196771532 },
                rgb{ 0.943563104, 0.190569326, 0.192719966 },
                rgb{ 1.03446543, 0.142470002, 0.144000396 },
                rgb{ 0.964306831, 0.0978192091, 0.0968069211 },
                rgb{ 0.839996696, 0.0675239936, 0.0634561256 },
                rgb{ 0.712002575, 0.0490103476, 0.0422157273 } },
    std::array{ rgb{ 0.0754670799, 0.0754659846, 0.0754675195 },
                rgb{ 0.242805764, 0.132854521, 0.132893518 },
                rgb{ 0.643212974, 0.205793843, 0.206715748 },
                rgb{ 0.943112373, 0.190123826, 0.192306906 },
                rgb{ 1.11001801, 0.144390106, 0.147140741 },
                rgb{ 1.23323953, 0.0997205973, 0.102532201 },
                rgb{ 1.38564765, 0.0598862097, 0.0628995448 },
                rgb{ 1.56193519, 0.0372900181, 0.0366776325 } },
    std::array{ rgb{ 0.180000082, 0.179999948, 0.180000335 },
                rgb{ 0.282857329, 0.157142833, 0.15714325 },
                rgb{ 0.480391443, 0.161398068, 0.161681682 },
                rgb{ 0.921212435, 0.186529696, 0.188585326 },
                rgb{ 0.685120583, 0.0992016941, 0.0996117592 },
                rgb{ 0.694286585, 0.0657140985, 0.0657147095 },
                rgb{ 0.796848714, 0.0429695919, 0.0429455116 },
                rgb{ 0.950543344, 0.0316601098, 0.0292283837 } },
    std::array{ rgb{ 0.096151486, 0.0961565599, 0.0961576998 },
                rgb{ 0.312626123, 0.168286428, 0.16853027 },
                rgb{ 0.57359457, 0.188644886, 0.190596148 },
                rgb{ 0.78943032, 0.170802966, 0.174756244 },
                rgb{ 0.929620624, 0.141453058, 0.145123661 },
                rgb{ 0.985131919, 0.113129005, 0.112992488 },
                rgb{ 0.975024521, 0.0917042047, 0.0848779082 },
                rgb{ 0.95874846, 0.0768463537, 0.0626847222 } },
    std::array{ rgb{ 0.0754639357, 0.0754632652, 0.075464569 },
                rgb{ 0.319439054, 0.171822801, 0.172109947 },
                rgb{ 0.722569764, 0.226935104, 0.2298076 },
                rgb{ 0.883554101, 0.183106169, 0.186342224 },
                rgb{ 0.868594348, 0.132554084, 0.132004261 },
                rgb{ 0.798795402, 0.0981785357, 0.0922968164 },
                rgb{ 0.730254292, 0.0771191567, 0.0661366135 },
                rgb{ 0.673042774, 0.0643871874, 0.0488970317 } },
    std::array{ rgb{ 0.0754639357, 0.0754632652, 0.075464569 },
                rgb{ 0.326760381, 0.175545216, 0.175850511 },
                rgb{ 0.726548612, 0.228430897, 0.231289327 },
                rgb{ 0.910241723, 0.184370503, 0.188502401 },
                rgb{ 1.00662923, 0.136351988, 0.139709353 },
                rgb{ 1.08325195, 0.0973219201, 0.0987959802 },
                rgb{ 1.19900727, 0.0681589022, 0.06695012 },
                rgb{ 1.36922085, 0.0527415127, 0.0446929336 } },
    std::array{ rgb{ 0.180000097, 0.179999948, 0.18000032 },
                rgb{ 0.282857358, 0.157142729, 0.157143325 },
                rgb{ 0.503570139, 0.1680554, 0.16886127 },
                rgb{ 0.853546739, 0.174945071, 0.178432912 },
                rgb{ 0.621446073, 0.0920790583, 0.0923029333 },
                rgb{ 0.694286942, 0.0657137856, 0.0657149851 },
                rgb{ 0.788515866, 0.048153203, 0.0462890528 },
                rgb{ 1.18066299, 0.0483071394, 0.0403907821 } },
  };
  float largest = 0;
  int index = 0;
  const typed_settings view (satcurvergb_view{});
  for (auto space : { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020 })
    for (int mode = 0; mode < 4; ++mode)
      {
        const satcurvergb_settings p{
          .saturation = { { 0, .55 }, { 1, .42 } },
          .brilliance = { { 0, .32 }, { .4, .66 }, { 1, .43 } },
          .formula
          = mode ? saturation_formula::ucs : saturation_formula::jzazbz,
          .use_guided_filter = mode != 1,
          .gf_radius = 2,
          .gf_feathering = 18,
          .gf_protect_center = .28,
          .gf_protect_width = .2,
          .noise_protection = mode == 3 ? 1.f : 0.f
        };
        save (p);
        _check (cases::reach (p, 64, 64) == (mode >= 2 ? 7 : 0));
        auto ctx = cases::context_of (input, {}, space);
        const auto op = present (bind_operation (p));
        const auto result = run_operation (input, op, ctx, device, budget);
        _check (result.stats.target == device);
        const auto &out = result.pixels;
        auto fractional = p;
        fractional.gf_radius = 2.75f;
        const auto half
            = run_operation (proxy, present (bind_operation (fractional)),
                             cases::context_of (proxy, {}, space), device,
                             budget)
                  .pixels;
        for (int i = 0; i < 8; i++)
          {
            _check (out (i - 5, 3, 3) == .6f);
            for (int c = 0; c < 3; c++)
              {
                _check (half (i - 5, 3, c) == out (i - 5, 3, c));
                const float delta
                    = std::abs (out (i - 5, 3, c) - expected[index][i][c]);
                if (!(delta <= .001f))
                  std::fprintf (
                      stderr, "%d swatch %d lane %d got %.8g expected %.8g\n",
                      index, i, c, out (i - 5, 3, c), expected[index][i][c]);
                _check (std::isfinite (delta));
                largest = std::max (delta, largest);
              }
          }
        ++index;
        ctx.view = &view;
        const auto mask
            = run_operation (input, op, ctx, device, budget).pixels;
        const auto picked = picked_saturation (
            { ramp (1), ramp (0), ramp (7) }, space, p.formula);
        for (int x = -5; x < 123; ++x)
          {
            _check (mask (x, 3, 3) == .6f && mask (x, 3, 0) == mask (x, 3, 2));
            _check (std::abs (2 * mask (x, 3, 0) - mask (x, 3, 1) - 1) < 1e-6);
          }
        if (mode >= 2)
          {
            const auto tile = input.crop (
                cases::needs (p, input.bounds (), { 11, 3, 11, 8 }));
            const auto part = cases::context_of (tile, input.bounds (), space);
            const auto cropped
                = run_operation (tile, op, part, device, budget).pixels;
            for (int x = 11; x < 22; ++x)
              for (int c = 0; c < 4; ++c)
                _check (std::abs (cropped (x, 4, c) - out (x, 4, c)) < .0001f);
            continue;
          }
        _check (picked[1] < .005 && picked[0] > picked[1]
                && picked[2] > picked[0]);
        _check (std::abs (mask (-4, 3, 1) - (1 - std::sqrt (picked[0])))
                < .0002f);
        device_stats stats{ device };
        device_chain chain (stats, budget, {});
        auto hist = saturation_histogram (chain, input, space, p.formula);
        std::uint32_t total = 0;
        for (int i = 0; i < 256; ++i)
          total += hist.at (0, i);
        _check (total == 1024 && hist.at (0, int (255 * picked[0])) >= 128);
      }
  std::fprintf (stderr, "max error %.8g\n", largest);
  _check (largest <= .001f);
}
