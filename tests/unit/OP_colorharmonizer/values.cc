/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colorharmonizer/palette.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numeric>

using namespace dt;
using namespace dt::ops;
using sample = std::array<float, 4>;
using harmony_settings = colorharmonizer_settings;

// J=.65, C=.04 (last swatch .004), hue turns .988, .012, .25, .249,
// .251, .523, .03. evaluate the pinned circular blend before conversion
// to RGB with the working profile; these swatches do not need gamut limiting

constexpr std::array rec709_input{
  sample{ 0.085021003f, 0.405141355f, 0.320302710f, 0.125f },
  sample{ 0.072317492f, 0.406110478f, 0.356205638f, 0.25f },
  sample{ 0.259549049f, 0.329022776f, 0.593096064f, 0.375f },
  sample{ 0.257829581f, 0.329545299f, 0.593182220f, 0.5f },
  sample{ 0.261271514f, 0.328500317f, 0.592997857f, 0.625f },
  sample{ 0.606692458f, 0.247530584f, 0.282963527f, 0.75f },
  sample{ 0.291022144f, 0.340242813f, 0.338004727f, 0.875f },
};

constexpr std::array rec709_pulled{
  sample{ 0.165436689f, 0.379235881f, 0.334181806f, 0.125f },
  sample{ 0.163892345f, 0.379321444f, 0.338939853f, 0.25f },
  sample{ 0.262424014f, 0.329043369f, 0.582044397f, 0.375f },
  sample{ 0.245160586f, 0.334658271f, 0.578411296f, 0.5f },
  sample{ 0.280634028f, 0.323262203f, 0.584149422f, 0.625f },
  sample{ 0.652483658f, 0.231179362f, 0.310380578f, 0.75f },
  sample{ 0.304637281f, 0.336570819f, 0.331645067f, 0.875f },
};

constexpr std::array rec709_protected{
  sample{ 0.141813923f, 0.386736147f, 0.331442512f, 0.125f },
  sample{ 0.137990630f, 0.386972350f, 0.342924536f, 0.25f },
  sample{ 0.261626032f, 0.329037770f, 0.585110497f, 0.375f },
  sample{ 0.248438598f, 0.333302525f, 0.582633256f, 0.5f },
  sample{ 0.275334670f, 0.324683503f, 0.586721533f, 0.625f },
  sample{ 0.640282983f, 0.235654867f, 0.301625734f, 0.75f },
  sample{ 0.293743127f, 0.339534274f, 0.336425053f, 0.875f },
};

constexpr std::array rec2020_input{
  sample{ 0.200623199f, 0.382058696f, 0.323913760f, 0.125f },
  sample{ 0.194526932f, 0.382479958f, 0.355944690f, 0.25f },
  sample{ 0.296870811f, 0.327222387f, 0.564382105f, 0.375f },
  sample{ 0.295967807f, 0.327585042f, 0.564477073f, 0.5f },
  sample{ 0.297775195f, 0.326859863f, 0.564276399f, 0.625f },
  sample{ 0.474403898f, 0.272749576f, 0.285151549f, 0.75f },
  sample{ 0.309264748f, 0.336816462f, 0.337431523f, 0.875f },
};

constexpr std::array rec2020_pulled{
  sample{ 0.243146740f, 0.363951497f, 0.335381475f, 0.125f },
  sample{ 0.242412043f, 0.363977521f, 0.339624893f, 0.25f },
  sample{ 0.298202746f, 0.327314422f, 0.554533418f, 0.375f },
  sample{ 0.289063245f, 0.331243475f, 0.551490950f, 0.5f },
  sample{ 0.307815213f, 0.323280527f, 0.556208257f, 0.625f },
  sample{ 0.498936384f, 0.261189332f, 0.309016979f, 0.75f },
  sample{ 0.316322341f, 0.334308398f, 0.331635914f, 0.875f },
};

constexpr std::array rec2020_protected{
  sample{ 0.230676920f, 0.369184978f, 0.333201194f, 0.125f },
  sample{ 0.228853201f, 0.369268443f, 0.343442357f, 0.25f },
  sample{ 0.297833028f, 0.327288968f, 0.557265775f, 0.375f },
  sample{ 0.290856277f, 0.330271265f, 0.555206440f, 0.5f },
  sample{ 0.305069796f, 0.324250533f, 0.558550021f, 0.625f },
  sample{ 0.492376267f, 0.264362289f, 0.301370288f, 0.75f },
  sample{ 0.310670172f, 0.336334991f, 0.335999037f, 0.875f },
};

static bool
_swatches (backend target, dt_colorspaces_color_profile_type_t working,
           const std::array<sample, 7> &samples,
           const std::array<sample, 7> &pulled,
           const std::array<sample, 7> &protected_output)
{
  const pixel_rect bounds{ -7, 3, int (samples.size ()), 1 };
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha }, { .5, -4, 7 });
  for (int i = 0; i < bounds.width; ++i)
    for (int c = 0; c < 4; ++c)
      input (bounds.x + i, bounds.y, c) = samples[i][c];

  harmony_settings p{ .rule = harmony_rule::custom,
                      .pull_strength = .8f,
                      .neutral_protection = 0,
                      .pull_width = .8f,
                      .custom_hue = { 0, .5f, .82f, .9f },
                      .num_custom_nodes = 2,
                      .node_saturation = { .6f, 1.2f, 0, 2 } };
  const auto context = cases::context_of (input, {}, working);
  const memory_budget budget{ 1 << 20 };
  for (const auto *expected : { &pulled, &protected_output })
    {
      const auto run = run_operation (input, present (bind_operation (p)),
                                      context, target, budget);
      if (run.stats.target != target || run.pixels.grid () != input.grid ()
          || run.pixels.format () != input.format ()
          || run.pixels.bounds () != bounds)
        return false;
      for (int i = 0; i < bounds.width; ++i)
        for (int c = 0; c < 4; ++c)
          {
            const float value = run.pixels (bounds.x + i, bounds.y, c);
            if (!(std::abs (value - (*expected)[i][c])
                  <= (c == 3 ? 0.f : .0003f)))
              {
                std::fprintf (stderr,
                              "swatch %d channel %d: %.8f expected %.8f\n", i,
                              c, value, (*expected)[i][c]);
                return false;
              }
          }
      p.neutral_protection = .8f;
    }

  device_stats stats{ target };
  device_chain chain (stats, budget, {});
  const auto histogram = measure_harmony (chain, input, working);
  for (const int bin : { 355, 4, 89, 90, 188 })
    if (!(histogram[bin] > .0399f))
      return false;
  if (std::abs (std::accumulate (histogram.begin (), histogram.end (), 0.f)
                - .24f)
      > .0001f)
    return false;
  return true;
}

static bool
_last_swatch (backend target)
{
  auto input = image_buffer::allocate (
      { 0, 0, 4, 1 }, { color_model::rgb, channel_role::alpha });
  constexpr std::array colors{
    rec709_input[1], rec709_input[2], rec709_input[5],
    sample{ .388594596f, .329765725f, .099244225f, 1 }
  };
  for (int x = 0; x < 4; ++x)
    for (int c = 0; c < 4; ++c)
      input (x, 0, c) = colors[x][c];
  harmony_settings p{ .rule = harmony_rule::custom,
                      .pull_strength = .8f,
                      .neutral_protection = 0,
                      .pull_width = .8f };
  const memory_budget budget{ 1 << 20 };
  const auto before = cases::apply (p, input, target, budget);
  p.custom_hue[3] = .77f;
  const auto after = cases::apply (p, input, target, budget);
  constexpr sample from{ .389818331f, .329401269f, .099092396f, 1 };
  constexpr sample to{ .365689748f, .336502425f, .103121420f, 1 };
  for (int c = 0; c < 4; ++c)
    {
      for (int x = 0; x < 3; ++x)
        if (before.pixels (x, 0, c) != after.pixels (x, 0, c))
          return false;
      if (std::abs (before.pixels (3, 0, c) - from[c]) > .0003f
          || std::abs (after.pixels (3, 0, c) - to[c]) > .0003f)
        return false;
    }
  return before.stats.target == target && after.stats.target == target;
}

static bool
_smoothing (backend target)
{
  const pixel_rect bounds{ -9, 13, 40, 19 };
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha }, { .5, -1, 2 });
  for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
    for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
      for (int c = 0; c < 4; ++c)
        input (x, y, c) = rec709_input[x < 0 ? 3 : 4][c];
  harmony_settings p{ .rule = harmony_rule::custom,
                      .pull_strength = .8f,
                      .neutral_protection = 0,
                      .pull_width = .8f,
                      .custom_hue = { 0, .5f, .82f, .9f },
                      .num_custom_nodes = 2,
                      .node_saturation = { .6f, 1.2f, 0, 2 } };
  const memory_budget budget{ 1 << 20 };
  auto unsmoothed = cases::apply (p, input, target, budget);
  p.smoothing = 1;
  auto smoothed = cases::apply (p, input, target, budget);
  if (unsmoothed.stats.target != target || smoothed.stats.target != target
      || cases::needs (p, bounds, { -1, 19, 1, 1 }, .5) != bounds)
    return false;
  const auto evaluate
      = [&] (int x, const auto &result) { return result.pixels (x, 19, 0); };
  if (!(evaluate (-1, smoothed) > evaluate (-1, unsmoothed)
        && evaluate (0, smoothed) < evaluate (0, unsmoothed)
        && evaluate (-1, smoothed) < evaluate (0, smoothed)))
    return false;
  for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
    for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
      if (smoothed.pixels (x, y, 3) != input (x, y, 3))
        return false;
  return true;
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  if (!_swatches (target, DT_COLORSPACE_LIN_REC709, rec709_input,
                  rec709_pulled, rec709_protected))
    return 1;
  if (!_swatches (target, DT_COLORSPACE_LIN_REC2020, rec2020_input,
                  rec2020_pulled, rec2020_protected))
    return 2;
  if (!_last_swatch (target) || !_smoothing (target))
    return 3;

  using enum harmony_rule;
  // pinned sector offsets at zero rotation, expressed independently in degrees
  constexpr int none = -1;
  constexpr std::array<std::array<int, 4>, 9> angles{
    { { 0, none, none, none },
      { 330, 0, 30, none },
      { 330, 0, 30, 180 },
      { 0, 180, none, none },
      { 0, 150, 210, none },
      { 330, 30, none, none },
      { 0, 120, 240, none },
      { 330, 30, 150, 210 },
      { 0, 90, 180, 270 } }
  };
  for (int i = 0; i < int (angles.size ()); ++i)
    {
      const auto rule = harmony_rule (i);
      const auto sectors = sector_angles ({ rule, 0 });
      const auto shifted = sector_angles ({ rule, 345 });
      const auto count = std::ranges::count_if (angles[i], [] (int degree)
                                                  { return degree != none; });
      if (sectors.count != count || shifted.count != count)
        return 4;
      for (int k = 0; k < sectors.count; ++k)
        if (std::abs (sectors.hue[k] - angles[i][k] / 360.f) > 2e-7f
            || std::abs (shifted.hue[k] - ((angles[i][k] + 345) % 360) / 360.f)
                   > 2e-7f)
          return 5;
    }
  if (std::abs (harmony_to_ryb (.1f) * 360.f - 228.4f) > .2f
      || harmony_to_ucs (0) != harmony_to_ucs (1))
    return 6;

  harmony_histogram histogram{};
  histogram[359] = histogram[0] = 1;
  harmony_settings selected{ .pull_strength = .8f, .smoothing = .2f };
  detect_harmony (selected, histogram);
  if (selected.rule != monochromatic
      || std::abs (std::remainder (palette_nodes (selected).hue[0], 1.f))
             > .006f
      || selected.pull_strength != .8f || selected.smoothing != .2f)
    return 7;

  for (int i = 0; i <= int (harmony_rule::custom); ++i)
    {
      edit image{};
      const harmony_settings p{ .rule = harmony_rule (i),
                                .anchor_hue = .32f,
                                .pull_strength = .4f,
                                .neutral_protection = .25f,
                                .pull_width = 1.6f,
                                .custom_hue = { .03f, .25f, .57f, .99f },
                                .num_custom_nodes = 3,
                                .node_saturation = { 1.1f, .8f, .9f, 1.7f },
                                .smoothing = .3f };
      image.stack = { { instance_id{ 8 }, p } };
      if (*decode_edit (encode_edit (cases::valid (image))) != image)
        return 8;
    }
  if (defaults (harmony_settings::name)
      != operation_values (harmony_settings{}))
    return 8;
  const auto nan = std::numeric_limits<float>::quiet_NaN ();
  for (const auto &p :
       { harmony_settings{ .num_custom_nodes = 1 },
         harmony_settings{ .num_custom_nodes = 5 },
         harmony_settings{ .custom_hue = { 0, .2f, .4f, nan } },
         harmony_settings{ .node_saturation = { 0, 1, 2, 2.01f } } })
    if (valid_operation (p))
      return 9;
}
