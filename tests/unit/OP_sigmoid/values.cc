/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/sigmoid/settings.h"
#include "runtime/frame_output.h"
#include "runtime/photo.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/UPGRADE/sample.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <source_location>
#include <string_view>

using namespace dt;
using ops::sigmoid_method;
using ops::sigmoid_primaries;

static void
_check (bool condition,
        std::source_location at = std::source_location::current ())
{
  if (!condition)
    {
      std::fprintf (stderr, "failed line %u\n", at.line ());
      std::abort ();
    }
}

static void
_close (double actual, double expected, double tolerance = 2e-5,
        std::source_location at = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= tolerance))
    {
      std::fprintf (stderr, "%.9g expected %.9g\n", actual, expected);
      _check (false, at);
    }
}

static auto
_mapped (const image_buffer &input, const sigmoid_settings &p,
         const bound_target &target, backend device,
         dt_colorspaces_color_profile_type_t working
         = DT_COLORSPACE_LIN_REC709)
{
  auto context = cases::context_of (input, {}, working);
  context.delivery = &target;
  return run_operation (input, present (bind_operation (p)), context, device,
                        memory_budget (SIZE_MAX))
      .pixels;
}

// more light never gives a darker gray, from none to far above the white
static void
_monotone (backend device)
{
  constexpr int count = 160;
  auto input = image_buffer::allocate (
      { 0, 0, count, 1 }, { color_model::rgb, channel_role::alpha });
  for (int x = 0; x < count; ++x)
    for (int c = 0; c < 4; ++c)
      input (x, 0, c) = c == 3 ? 1
                        : x    ? float (std::pow (10., x / 4. - 36))
                               : 0;
  const auto target
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  for (const float contrast : { .1f, 1.5f, 10.f })
    for (const float skew : { -1.f, 0.f, 1.f })
      for (const float white : { .2f, 1.f, 16.f })
        for (const float black : { 0.f, .000152f })
          {
            const sigmoid_settings p{ contrast, skew, white, black,
                                      sigmoid_method::rgb_ratio };
            const auto out = _mapped (input, p, target, device);
            _close (out (0, 0, 0), black, 1e-6);
            auto channels = p;
            channels.method = sigmoid_method::per_channel;
            _close (_mapped (input, channels, target, device) (0, 0, 0), black,
                    1e-6);
            for (int x = 1; x < count; ++x)
              _check (out (x, 0, 0) >= out (x - 1, 0, 0) - 1e-5f * white);
          }
}

constexpr double gray = .1845;

// a zero-black, zero-skew curve is a Hill function. its half-saturation
// constant follows from f(gray) = gray and its exponent from f'(gray)
static double
_hill (double x, double white)
{
  const double power = 1.5 * (1 - gray) / (1 - gray / white);
  return white / (1 + (white / gray - 1) * std::pow (gray / x, power));
}

static void
_methods (backend device)
{
  constexpr std::array<std::array<float, 4>, 7> samples{
    { { 0, 0, 0, .3f },
      { float (gray), float (gray), float (gray), .2f },
      { 4, 4, 4, .9f },
      { 9, 2, .01f, 1 },
      { .125f, 3, 20, .4f },
      { 2, 8, -1, .5f },
      { -1, -1, -1, .74f } }
  };
  constexpr int count = std::size (samples);
  auto input = image_buffer::allocate (
      { -7, 15, count, 1 }, { color_model::rgb, channel_role::alpha });
  for (int x = 0; x < count; ++x)
    for (int c = 0; c < 4; ++c)
      input (x - 7, 15, c) = samples[x][c];

  using enum sigmoid_method;
  for (const double white : { 1., 2. })
    {
      const auto target
          = bind_target ({ DT_COLORSPACE_LIN_REC709, "", DT_INTENT_PERCEPTUAL,
                           0, float (203 * white) });
      const auto ratio = _mapped (input, { .black = 0, .method = rgb_ratio },
                                  target, device);
      const auto uncoupled
          = _mapped (input, { .black = 0, .hue = 0 }, target, device);
      const auto hue = _mapped (input, { .black = 0 }, target, device);

      for (int i = 0; i < count; ++i)
        {
          const auto x = i - 7;
          const auto &sample = samples[i];
          const double mean
              = std::max (0., (sample[0] + sample[1] + sample[2]) / 3.);
          const auto avg = [&] (const image_buffer &result)
            {
              return (result (x, 15, 0) + result (x, 15, 1)
                      + result (x, 15, 2))
                     / 3.;
            };
          _close (avg (ratio), _hill (mean, white));
          for (const auto *result : { &ratio, &uncoupled, &hue })
            _check ((*result) (x, 15, 3) == sample[3]);
          for (int c = 0; c < 3; ++c)
            _check (ratio (x, 15, c) >= -2e-6
                    && ratio (x, 15, c) <= white + 2e-6);
          if (i == 3 || i == 4)
            {
              // the hue coordinate is affine-invariant for both methods
              const int lo = i == 3 ? 2 : 0, hi = i == 3 ? 0 : 2, mid = 1;
              const double coordinate
                  = (sample[mid] - sample[lo]) / (sample[hi] - sample[lo]);
              for (const auto *result : { &ratio, &hue })
                _close (((*result) (x, 15, mid) - (*result) (x, 15, lo))
                            / ((*result) (x, 15, hi) - (*result) (x, 15, lo)),
                        coordinate);
              for (int c = 0; c < 3; ++c)
                _close (uncoupled (x, 15, c), _hill (sample[c], white));
            }
        }

      // for just the red inset, the new red XYZ is a weighted sum of red
      // and white after normalizing each by X + Y + Z. preserve the white
      // by compensating the green and blue columns with the remaining weight
      constexpr double red_sum = .6724409856, white_sum = 2.7891;
      const double u = .75 / red_sum, v = .25 / white_sum;
      const double k = v / (u + v);
      for (const float purity : { 0.f, 1.f })
        {
          const auto inset = _mapped (
              input,
              { .black = 0, .hue = 0, .red_inset = .25f, .purity = purity },
              target, device);
          for (int i : { 3, 4 })
            {
              const auto &sample = samples[i];
              const auto red = _hill (sample[0], white);
              _close (inset (i - 7, 15, 0), red);
              for (int c : { 1, 2 })
                {
                  const auto mapped
                      = _hill (k * sample[0] + (1 - k) * sample[c], white);
                  _close (inset (i - 7, 15, c),
                          (mapped - purity * k * red) / (1 - purity * k));
                }
            }
        }

      using enum sigmoid_primaries;
      const auto standard
          = _mapped (input, {}, target, device, DT_COLORSPACE_LIN_REC2020);
      for (const auto base : { working, rec2020, display_p3, adobe_rgb, srgb })
        {
          const sigmoid_settings custom{ .base = base,
                                         .red_inset = .25f,
                                         .red_rotation = .16f,
                                         .green_inset = .16f,
                                         .green_rotation = -.04f,
                                         .blue_inset = .32f,
                                         .blue_rotation = .1f,
                                         .purity = .6f };
          const auto adjusted = _mapped (input, custom, target, device,
                                         DT_COLORSPACE_LIN_REC2020);
          for (int c = 0; c < 3; ++c)
            _close (adjusted (-6, 15, c), gray);
          _check (std::abs (adjusted (-4, 15, 0) - standard (-4, 15, 0))
                  > .01);
          if (base == working)
            for (auto member : { &sigmoid_settings::red_inset,
                                 &sigmoid_settings::red_rotation,
                                 &sigmoid_settings::green_inset,
                                 &sigmoid_settings::green_rotation,
                                 &sigmoid_settings::blue_inset,
                                 &sigmoid_settings::blue_rotation,
                                 &sigmoid_settings::purity })
              {
                auto changed = custom;
                changed.*member = 0;
                const auto compared = _mapped (input, changed, target, device,
                                               DT_COLORSPACE_LIN_REC2020);
                double difference = 0;
                for (int x : { -4, -3, -2 })
                  for (int c = 0; c < 3; ++c)
                    difference += std::abs (adjusted (x, 15, c)
                                            - compared (x, 15, c));
                _check (difference > 1e-4);
              }
          auto ignored = custom;
          ignored.method = rgb_ratio;
          ignored.black = 0;
          const auto color_independent
              = _mapped (input, ignored, target, device);
          for (int x : { -4, -3, -2 })
            for (int c = 0; c < 3; ++c)
              _check (color_independent (x, 15, c) == ratio (x, 15, c));

          auto extreme = custom;
          extreme.red_inset = extreme.green_inset = extreme.blue_inset = .99f;
          extreme.purity = 1;
          extreme.red_rotation = extreme.green_rotation = extreme.blue_rotation
              = -.4f;
          const auto edge = _mapped (input, extreme, target, device,
                                     DT_COLORSPACE_PROPHOTO_RGB);
          for (int c = 0; c < 3; ++c)
            {
              _check (std::isfinite (edge (-4, 15, c)));
              _close (edge (-6, 15, c), gray);
            }
        }
    }
}

static void
_stored ()
{
  const auto saved = decode_edit (
      cases::read_bytes (std::filesystem::path (DT_FIXTURES) / "v1.edit"));
  const auto i = std::ranges::find_if (
      saved->stack, [] (const instance &item)
        { return item.params.is<sigmoid_settings> (); });
  _check (i != saved->stack.end ());
  _check (
      i->params.as<sigmoid_settings> ()
      == sigmoid_settings{ 2.5f, -.25f, 4, .001f, sigmoid_method::rgb_ratio });
  _check (*decode_edit (encode_edit (saved)) == *saved);

  auto rejected = defaults ("sigmoid");
  rejected.fields.at ("method") = 2;
  _check (!valid_operation (rejected));
  rejected = defaults ("sigmoid");
  rejected.fields.at ("red_inset") = 1.f;
  _check (!valid_operation (rejected));

  const auto &spec = operation ("sigmoid");
  _check (spec.presets.size () == 5);
  constexpr std::array<sigmoid_settings, 3> trio{
    { { .contrast = 1.22f, .skew = .65f },
      { .contrast = 1.6f, .skew = -.2f, .hue = 0 },
      { .contrast = 1, .method = sigmoid_method::rgb_ratio, .hue = 0 } }
  };
  for (std::size_t n = 0; n < std::size (trio); ++n)
    _check (preset (spec.name, spec.presets[n + 1]).as<sigmoid_settings> ()
            == trio[n]);
  const auto smooth
      = preset (spec.name, spec.presets.back ()).as<sigmoid_settings> ();
  _check (smooth.base == sigmoid_primaries::rec2020 && smooth.red_inset == .1f
          && smooth.green_inset == .1f && smooth.blue_inset == .15f);
  _close (smooth.red_rotation * 180 / std::numbers::pi, 2);
  _close (smooth.green_rotation * 180 / std::numbers::pi, -1);
  _close (smooth.blue_rotation * 180 / std::numbers::pi, -3);

  for (const auto &choice : spec.presets)
    {
      auto edited = *saved;
      edited.stack.at (i - saved->stack.begin ()).params
          = preset (spec.name, choice);
      _check (*decode_edit (encode_edit (cases::valid (edited))) == edited);
    }
}

static void
_delivery (const cases::profile &paths)
{
  const auto path = paths.home / "chart.tif";
  cases::write_chart (path);
  auto source = pinned_source::read (path).value ();
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.working = DT_COLORSPACE_LIN_REC709;
  image.output = { DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 };
  const auto hdr = bind_target (
      { DT_COLORSPACE_LIN_REC709, "", DT_INTENT_PERCEPTUAL, 0, 406 });
  const auto p3_hdr = bind_target (
      { DT_COLORSPACE_PQ_P3, "", DT_INTENT_PERCEPTUAL, 0, 406 });
  const auto sdr = bind_target (image.output);

  for (const auto method :
       { sigmoid_method::per_channel, sigmoid_method::rgb_ratio })
    {
      image.stack
          = { { instance_id{ 1 }, sigmoid_settings{ .method = method } } };
      const auto edit = cases::valid (image);
      const auto original = decode_original (*edit, resources);
      render_options view{ original.rgb ().bounds () };
      view.display = display_targets{ sdr };
      const auto capture = capture_request (edit, resources, view);
      view.display = display_targets{ hdr };
      const auto monitor = capture_request (edit, resources, view);
      const auto delivery = capture_request (edit, resources, view, hdr);
      const auto p3 = capture_request (edit, resources, view, p3_hdr);
      const auto a = evaluate_photo (capture, original);
      const auto b = evaluate_photo (monitor, original);
      const auto c = evaluate_photo (delivery, original);
      const auto d = evaluate_photo (p3, original);
      _check (capture->delivery == monitor->delivery
              && capture->delivery == sdr);
      _check (delivery->delivery == hdr && p3->delivery == p3_hdr);
      _check (a.pixels (0, 0, 2) == b.pixels (0, 0, 2));
      _check (std::abs (b.pixels (0, 0, 2) - c.pixels (0, 0, 2)) > .01f);
      _check (c.pixels (0, 0, 2) == d.pixels (0, 0, 2));
      view.display.reset ();
      const auto output = capture_request (edit, resources, view, p3_hdr);
      _check (make_frame (*output, d).encoding == DT_COLORSPACE_DISPLAY_P3);
    }
}

int
main (int argc, char **argv)
{
  const cases::profile paths;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _monotone (device);
  _methods (device);
  if (device == backend::cpu)
    {
      _stored ();
      _delivery (paths);
    }
}
