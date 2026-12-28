/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/dither/settings.h"
#include "ops/profile_gamma/settings.h"
#include "ops/rgblevels/settings.h"
#include "runtime/analysis.h"
#include "runtime/operation.h"
#include "runtime/photo.h"
#include "runtime/tiles.h"
#include "session/edit_action.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("rgb levels failed at line "
                              + std::to_string (at.line ()));
}

static bool
_near (double actual, double expected)
{
  return std::abs (actual - expected) <= 2e-6 * (1 + std::abs (expected));
}

static double
_reference_curve (double sample, const level_points &points)
{
  auto [low, mid, high] = points;
  if (sample <= low)
    return 0;
  const double width = double (high) - low;
  const double gamma
      = std::pow (10., (2 * (double (mid) - low) - width) / width);
  double x = (sample - low) / width;
  if (x < 1)
    x = std::floor (x * 65536) / 65536;
  return std::pow (x, gamma);
}

static double
_reference_norm (preserve_colors norm, const std::array<float, 4> &rgb,
                 dt_colorspaces_color_profile_type_t profile)
{
  const auto [r, g, b, a]
      = std::array<double, 4>{ rgb[0], rgb[1], rgb[2], rgb[3] };
  switch (norm)
    {
    case preserve_colors::luminance:
      // independently calculated D50 ICC colorants for Rec.709 and Rec.2020
      if (profile == DT_COLORSPACE_LIN_REC709)
        return .2224817884 * r + .7169127513 * g + .0606054604 * b;
      return .2790405552 * r + .6753473430 * g + .0456121018 * b;
    case preserve_colors::maximum:
      return std::max ({ r, g, b });
    case preserve_colors::average:
      return (r + g + b) / 3;
    case preserve_colors::sum:
      return r + g + b;
    case preserve_colors::norm:
      return std::sqrt (r * r + g * g + b * b);
    case preserve_colors::power:
      return (r * r * r + g * g * g + b * b * b) / (r * r + g * g + b * b);
    case preserve_colors::none:
      throw std::logic_error ("none has no norm");
    }
  std::unreachable ();
}

static image_buffer
_fixture ()
{
  auto pixels = image_buffer::allocate (
      { -4, 5, 4, 2 }, { color_model::rgb, channel_role::alpha });
  constexpr std::array<std::array<float, 4>, 8> swatches{
    { { 2.f, 2.f, 2.f, .3f },
      { -.10f, .20f, .30f, .4f },
      { .125f, .40f, .36f, .7f },
      { -.1f, -.2f, -.3f, .5f },
      { 1.5f, 1.2f, .9f, .8f },
      { .50f, .60f, .70f, 1.f },
      { .75f, .80f, .81f, .65f },
      { -.2f, -.3f, -.4f, 0.f } }
  };
  for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 4; ++x)
      for (int c = 0; c < 4; ++c)
        pixels (x - 4, y + 5, c) = swatches.at (4 * y + x)[c];
  return pixels;
}

static void
_ranges (const image_buffer &pixels, backend device)
{
  constexpr std::array<rgb_range_source, 10> sources{
    rgb_range_source::all,     rgb_range_source::luminance,
    rgb_range_source::maximum, rgb_range_source::average,
    rgb_range_source::sum,     rgb_range_source::norm,
    rgb_range_source::power,   rgb_range_source::red,
    rgb_range_source::green,   rgb_range_source::blue
  };
  constexpr std::array<std::pair<double, double>, 10> expected{
    { { .125, .81 },
      { .13931600952, .789481964884 },
      { .3, .81 },
      { .4 / 3, 2.36 / 3 },
      { .4, 2.36 },
      { .374165738677, 1.36330480818 },
      { .034 / .14, 1.465316 / 1.8586 },
      { .125, .75 },
      { .2, .8 },
      { .3, .81 } }
  };
  measurement_request request{ measurement_kind::range,
                               measurement_space::working,
                               { -3, 5, 2, 2 },
                               instance_id{ 1 },
                               true };
  const auto rendered = run_device (
      device, memory_budget (4096), {},
      [&] (device_chain &chain)
        {
          for (std::size_t i = 0; i < sources.size (); ++i)
            {
              request.range = sources[i];
              const auto reading
                  = measure (chain, pixels, request, DT_COLORSPACE_LIN_REC709);
              const auto &values = std::get<measured_range> (reading.values);
              _check (reading.request == request
                      && values.limits.has_value ());
              const auto [lo, hi] = *values.limits;
              _check (_near (lo, expected[i].first));
              _check (_near (hi, expected[i].second));
            }
          request.range = rgb_range_source::red;
          request.region = {};
          const auto whole = measure (chain, pixels, request);
          _check (whole.request.region == pixels.bounds ());
          const auto &wide = std::get<measured_range> (whole.values).limits;
          _check (wide == std::pair{ .125f, 2.f });
          request.region = { -1, 5, 1, 2 };
          _check (!std::get<measured_range> (
                       measure (chain, pixels, request).values)
                       .limits);
          request.region = { 3, 4, 1, 2 };
          _check (!std::get<measured_range> (
                       measure (chain, pixels, request).values)
                       .limits);
          return std::optional<image_buffer>{};
        });
  _check (rendered.stats.target == device);
}

static void
_pixels (const image_buffer &pixels, backend device)
{
  rgblevels_settings p;
  p.levels = { level_points{ .125f, .5f, .875f },
               level_points{ 0, .25f, .75f }, level_points{ .25f, .75f, 1 } };
  for (const auto working :
       { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020 })
    for (const auto mode : { levels_mode::linked, levels_mode::independent })
      {
        p.mode = mode;
        for (int preserve = 0; preserve <= int (preserve_colors::power);
             ++preserve)
          {
            p.preserve = preserve_colors (preserve);
            const auto context = cases::context_of (pixels, {}, working);
            const auto rendered
                = run_operation (pixels, present (bind_operation (p)), context,
                                 device, memory_budget (4096));
            _check (rendered.stats.target == device);
            const auto &output = rendered.pixels;
            const bool linked = mode == levels_mode::linked;
            for (int y = 5; y < 7; ++y)
              for (int x = -4; x < 0; ++x)
                {
                  const std::array rgb{ pixels (x, y, 0), pixels (x, y, 1),
                                        pixels (x, y, 2), pixels (x, y, 3) };
                  const bool ratio
                      = linked && p.preserve != preserve_colors::none;
                  double scale = 0;
                  if (ratio)
                    {
                      const auto n
                          = _reference_norm (p.preserve, rgb, working);
                      if (n > p.levels[0][0])
                        scale = _reference_curve (n, p.levels[0]) / n;
                    }
                  for (int c = 0; c < 3; ++c)
                    {
                      const auto value
                          = ratio ? rgb[c] * scale
                                  : _reference_curve (
                                        rgb[c], p.levels[linked ? 0 : c]);
                      _check (_near (output (x, y, c), value));
                    }
                  _check (output (x, y, 3) == rgb[3]);
                }
          }
      }
}

static void
_highlights (backend device)
{
  auto input = image_buffer::allocate (
      { 0, 0, 1, 1 }, { color_model::rgb, channel_role::alpha });
  input (0, 0, 0) = .01f;
  input (0, 0, 1) = 1e9f;
  input (0, 0, 2) = 0.f;
  input (0, 0, 3) = .75f;
  constexpr level_points steep{ 0, .8539742f, 1 };
  rgblevels_settings p;
  p.mode = levels_mode::independent;
  p.levels[1] = steep;
  const auto run = [&]
    {
      const auto result
          = cases::apply (p, input, device, memory_budget (4096));
      _check (result.stats.target == device);
      return result.pixels;
    };
  constexpr float maximum = std::numeric_limits<float>::max ();
  _check (run () (0, 0, 1) == maximum);

  p.mode = levels_mode::linked;
  p.levels[0] = steep;
  const auto output = run ();
  constexpr double y = .2224817884 * .01 + .7169127513 * 1e9;
  const auto red = .01 * _reference_curve (y, steep) / y;
  _check (std::abs (output (0, 0, 0) / red - 1) <= 2e-5);
  _check (output (0, 0, 1) == maximum && output (0, 0, 2) == 0.f
          && output (0, 0, 3) == .75f);
}

static void
_stage (const image_buffer &pixels, backend device)
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  input_facts facts{};
  facts.decoder = image_decoder::pfm;
  facts.full = facts.active = pixels.bounds ();
  facts.working = DT_COLORSPACE_LIN_REC709;
  const decoded_image original{ source.id (), facts, pixels };
  edit image = *initial_edit (original);
  image.color.gamut = color_gamut::unlimited;
  constexpr instance_id id{ 1 };
  rgblevels_settings p;
  p.mode = levels_mode::independent;
  p.levels[0] = { 0, .25f, .5f };
  image.stack = { instance{ id, p } };
  const pixel_rect patch{ -3, 5, 2, 2 };
  render_options options{ { -4, 5, 1, 1 } };
  options.measurements
      = { { measurement_kind::range, measurement_space::working, patch, id,
            true, rgb_range_source::red } };
  const auto frozen
      = capture_request (cases::valid (image), resources, options);
  tile_stats stats;
  const auto result
      = evaluate_tiled (frozen, original, memory_budget (1 << 20),
                        { .stats = &stats, .device = device });
  _check (result.pixels.bounds () == options.region && !stats.whole_frame);
  _check (stats.device_tiles == (device == backend::cpu ? 0 : 1));
  const auto &reading = result.observations.at (0);
  _check (reading.request.region == patch);
  const auto whole = evaluate_photo (frozen, original);
  _check (
      std::get<measured_range> (reading.values).limits
      == std::get<measured_range> (whole.observations.at (0).values).limits);
  _check (std::get<measured_range> (reading.values).limits
          == std::pair{ .125f, .75f });
  _check (_near (result.pixels (-4, 5, 0), 4.f));
}

static void
_boundaries ()
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 2 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  constexpr pixel_rect full{ 0, 0, 3, 2 }, patch{ 0, 0, 2, 2 };
  auto pixels = image_buffer::allocate (
      full, { color_model::rgb, channel_role::alpha });
  constexpr std::array light{ .045f, .09f, .72f };
  for (int x = 0; x < full.width; ++x)
    for (int y = 0; y < full.height; ++y)
      for (int c = 0; c < 4; ++c)
        pixels (x, y, c) = c == 3 ? .75f : light[x];
  input_facts facts{};
  facts.decoder = image_decoder::pfm;
  facts.full = facts.active = full;
  facts.working = DT_COLORSPACE_LIN_REC709;
  const decoded_image original{ source.id (), facts, pixels };
  edit image = *initial_edit (original);
  image.color.gamut = color_gamut::unlimited;
  image.output.type = DT_COLORSPACE_SRGB;
  constexpr instance_id transfer{ 1 }, levels{ 2 }, poster{ 3 };
  rgblevels_settings p;
  p.preserve = preserve_colors::none;
  p.levels[0] = { 0, .25f, .5f };
  image.stack = { { transfer, profile_gamma_settings{} },
                  { levels, p },
                  { poster, dither_settings{ dither_method::posterize8 } } };
  render_options options{ .region = { 2, 0, 1, 1 },
                          .purpose = render_purpose::export_file };
  options.measurements
      = { { measurement_kind::picker,
            measurement_space::input_rgb,
            { 0, 0, 1, 1 },
            transfer,
            true },
          { measurement_kind::range, measurement_space::working, patch, levels,
            true, rgb_range_source::red },
          { measurement_kind::range,
            measurement_space::working,
            {},
            levels,
            true,
            rgb_range_source::luminance },
          { measurement_kind::range, measurement_space::working, patch, poster,
            true, rgb_range_source::red },
          { measurement_kind::picker,
            measurement_space::delivery,
            { 0, 0, 1, 1 },
            poster,
            true } };
  const auto render = [&]
    {
      const auto request
          = capture_request (cases::valid (image), resources, options);
      return evaluate_tiled (request, original, memory_budget (8 << 20));
    };
  const auto bounds
      = [] (const evaluated_image &result, std::size_t index, pixel_rect area,
            double low, double high,
            std::source_location at = std::source_location::current ())
    {
      const auto &reading = result.observations.at (index);
      const auto &range = std::get<measured_range> (reading.values).limits;
      _check (range && reading.request.region == area, at);
      _check (_near (range->first, low) && _near (range->second, high), at);
    };
  const auto encoded = [] (double linear)
    { return 1.055 * std::pow (linear, 1. / 2.4) - .055; };
  const auto decoded
      = [] (double signal) { return std::pow ((signal + .055) / 1.055, 2.4); };

  // default transfer maps the three native inputs to .3, .4 and .7
  const auto scene = render ();
  _check (_near (
      std::get<picker_values> (scene.observations[0].values).mean[0], .045));
  bounds (scene, 1, patch, .3, .4);
  bounds (scene, 2, full, .3, .7);
  const double low = _reference_curve (.3, p.levels[0]);
  const double high = _reference_curve (.4, p.levels[0]);
  bounds (scene, 3, patch, low, high);
  _check (
      _near (std::get<picker_values> (scene.observations[4].values).mean[0],
             encoded (low)));

  // moving an enabled working operation last keeps the dither in linear RGB
  std::swap (image.stack[1], image.stack[2]);
  const auto early = render ();
  _check (!early.output && scene.output.has_value ());
  bounds (early, 1, patch, 2. / 7, 3. / 7);
  bounds (early, 2, full, 2. / 7, 5. / 7);
  bounds (early, 3, patch, .3, .4);

  // a bypassed working operation still receives a range observation. the
  // dither stays in delivery and its encoded samples return to working light
  image.stack.back ().enabled = false;
  const auto returned = render ();
  _check (returned.output.has_value ());
  bounds (returned, 1, patch, decoded (4. / 7), decoded (5. / 7));
  bounds (returned, 2, full, decoded (4. / 7), decoded (6. / 7));
  bounds (returned, 3, patch, .3, .4);
  _check (
      _near (std::get<picker_values> (returned.observations[4].values).mean[0],
             encoded (.3)));
}

static void
_settings ()
{
  rgblevels_settings p;
  _check (defaults ("rgblevels") == p);
  _check (operation ("rgblevels").presets.empty ());
  const auto moved = move_level ({ 0, .25f, 1 }, 0, .5f);
  _check (moved == level_points{ .5f, .625f, 1 });
  _check (_near (move_level ({ 0, .25f, 1 }, 0, 1)[0], .8f));
  _check (move_level ({ 0, .5f, 1 }, 1, 0)[1] == .05f);
  _check (pick_level (default_levels, 0, -.025f)[0] == -.025f);
  _check (pick_level (default_levels, 2, 1.25f)[2] == 1.25f);
  _check (pick_level (default_levels, 1, 1.25f) == default_levels);
  _check (!automatic_levels (1.5f, 2) && !automatic_levels (1, 0));
  p.levels[0] = { .2f, 0, .8f };
  _check (!valid_operation (p));
  p.levels[0] = { .5f, .5f, .5f };
  _check (!valid_operation (p));

  const instance_id id{ 1 };
  edit initial;
  initial.stack = { instance{ id, rgblevels_settings{}, false } };
  edit_session editor (cases::valid (initial));
  edit_events changes;
  edit_actions actions (editor, changes);
  _check (editor.revisions ().size () == 1);
  p = {};
  p.mode = levels_mode::independent;
  p.levels[1] = automatic_levels (.125f, .75f).value ();
  _check (actions.send (editor.id (),
                        replace_settings{ .target = id,
                                          .params = p,
                                          .enable = activation::always })
          == action_result::changed);
  const auto adjusted = editor.accepted ();
  _check (adjusted->stack.front ().enabled
          && adjusted->stack.front ().params == p
          && editor.revisions ().size () == 2);
  _check (*decode_edit (encode_edit (adjusted)) == *adjusted);
  _check (actions.send (editor.id (), undo{}) == action_result::changed);
  _check (*editor.current () == initial);
  _check (actions.send (editor.id (), redo{}) == action_result::changed);
  _check (*editor.current () == *adjusted);
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto pixels = _fixture ();
  _ranges (pixels, device);
  _pixels (pixels, device);
  _highlights (device);
  _stage (pixels, device);
  _boundaries ();
  _settings ();
}
