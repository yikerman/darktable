/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/dither/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "ops/profile_gamma/settings.h"
#include "runtime/point.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <jpeglib.h>

using namespace dt;
using cases::check;
using ops::profile_gamma_settings;
using ops::transfer_mode;

static void
_close (float value, double reference, double tolerance = 2e-5,
        std::source_location site = std::source_location::current ())
{
  if (!(std::abs (value - reference) <= tolerance))
    {
      std::fprintf (stderr, "got %.9g, expected %.9g\n", value, reference);
      check (false, site);
    }
}

static void
_curves (backend device)
{
  constexpr std::array levels{ -.02f, 0.f, .045f, .18f, .36f, .72f, 1.f, 2.f };
  // measured at 568e41788a src/iop/profile_gamma.c:294-310, to four decimals
  constexpr std::array gamma{ 0., 0., .1208, .4208, .6175, .8611, 1., 1.3693 };
  const pixel_rect area{ 0, 0, int (levels.size ()), 1 };
  auto input = image_buffer::allocate (
      area, { color_model::rgb, channel_role::alpha });
  for (int i = 0; i < area.width; ++i)
    for (int c = 0; c < 4; ++c)
      input (i, 0, c) = c == 3 ? i * .125f : levels[i];

  const auto &spec = operation ("profile_gamma");
  auto params = defaults (spec.name);
  check (params == operation_values (profile_gamma_settings{}));
  check (!spec.initial && spec.instances == instance_policy::single
         && spec.presets.size () == 5);
  for (int i = 0; i < 5; ++i)
    {
      const auto p
          = preset (spec.name, spec.presets[i]).as<profile_gamma_settings> ();
      check (p.mode == transfer_mode::logarithmic && p.grey_point == 18
             && p.dynamic_range == 8 + 2 * i && p.shadows_range == -6 - 1.5 * i
             && p.gamma == 0 && p.linear == 0);
    }
  const auto run = [&] (profile_gamma_settings settings)
    {
      return cases::apply (settings, input, device, memory_budget (1 << 20))
          .pixels;
    };
  const auto log = run ({});
  const auto power = run ({ .mode = transfer_mode::gamma });
  const auto toe
      = run ({ .mode = transfer_mode::gamma, .linear = 1, .gamma = 0 });
  const auto root
      = run ({ .mode = transfer_mode::gamma, .linear = 0, .gamma = .5f });
  const auto flat
      = run ({ .mode = transfer_mode::gamma, .linear = 0, .gamma = 0 });
  for (int i = 0; i < area.width; ++i)
    {
      const auto x = levels[i];
      constexpr auto floor = 0x1p-16;
      const auto expected
          = std::max (floor, (std::log2 (std::max (x / .18, floor)) + 5) / 10);
      _close (log (i, 0, 0), expected);
      _close (power (i, 0, 1), gamma[i], 6e-5);
      _close (flat (i, 0, 2), 1);
      if (x < 1)
        {
          const double quantized
              = std::floor (std::max (0.f, x) * 65536) / 65536;
          _close (toe (i, 0, 2), quantized);
          _close (root (i, 0, 0), std::sqrt (quantized));
        }
      check (log (i, 0, 3) == input (i, 0, 3)
             && power (i, 0, 3) == input (i, 0, 3));
    }

  params.patch ({ { "security_factor", -100.f } });
  check (params.get ("dynamic_range") == .01f
         && params.get ("shadows_range") == 0);
  params.patch ({ { "security_factor", 0.f } });
  check (params == defaults (spec.name));
  params.patch ({ { "dynamic_range", 24.f }, { "shadows_range", -12.f } });
  const auto before = params;
  params.patch ({ { "security_factor", 100.f } });
  check (params.get ("dynamic_range") == 32
         && params.get ("shadows_range") == -16);
  params.patch ({ { "security_factor", 0.f } });
  check (params == before);
  params.patch ({ { "dynamic_range", 0.f } });
  check (!valid_operation (params));

  profile_gamma_settings stale{ .dynamic_range = 25,
                                .original_black = -5,
                                .original_range = 10 };
  check (!valid_operation (stale));
  stale.security_factor = 25;
  stale.shadows_range = -6.25f;
  check (!valid_operation (stale));
  stale.dynamic_range = 12.5f;
  check (valid_operation (stale));
  stale.original_black = -4;
  check (!valid_operation (stale));
  stale.original_range = 0;
  check (!valid_operation (stale));
  for (const float start : { -75.f, 0.f, 33.33f, 100.f })
    {
      const operation_values interval = profile_gamma_settings{
        .shadows_range = -15, .dynamic_range = 25, .security_factor = start
      };
      auto scaled = interval;
      for (const float safety : { -100.f, 100.f, -37.1f, start })
        {
          scaled.patch ({ { "security_factor", safety } });
          check (valid_operation (scaled));
        }
      check (scaled == interval);
    }

  // the safety factor applies to the measured interval, before slider limits
  profile_gamma_settings picked{ .security_factor = 100 };
  const std::array gray{ .25f, .25f, .25f };
  pick_levels (picked, ops::profile_pick::levels, { gray, gray, gray });
  check (picked.dynamic_range == .01f);
  params = picked;
  params.patch ({ { "security_factor", 0.f } });
  params.patch ({ { "security_factor", 100.f } });
  check (params == operation_values (picked));
  picked.security_factor = -80.f;
  pick_levels (picked, ops::profile_pick::levels,
               { gray, { .0625f, .0625f, .0625f }, { 1, 1, 1 } });
  params = picked;
  check (valid_operation (params));
  params.patch ({ { "security_factor", -100.f } });
  params.patch ({ { "security_factor", picked.security_factor } });
  check (params == operation_values (picked));
  picked.security_factor = 100;
  const auto dark = .25f * std::exp2 (-.003f);
  const auto light = .25f * std::exp2 (.003f);
  pick_levels (picked, ops::profile_pick::levels,
               { gray, { dark, dark, dark }, { light, light, light } });
  _close (picked.dynamic_range, .012);
}

constexpr instance_id transfer{ 30 };
static valid_edit
_style (const edit &base)
{
  edit style;
  style.stack = { { transfer, profile_gamma_settings{} } };
  const auto fragment
      = decode_fragment (encode_fragment (cases::fragment (style)));
  const auto added = checked (append_fragment (base, fragment));
  check (*checked (append_fragment (*added, fragment)) == *added);
  check (*checked (replace_operations (*added, fragment)) == *added);
  check (*decode_edit (encode_edit (added)) == *added);
  check (!insert_default (*added, style.stack.front ()));
  return added;
}

static void
_raw (const cases::profile &paths, backend device)
{
  const auto file = paths.output / "mixture.dng";
  cases::write_sensor (file, { input_kind::bayer, 32, true },
                       [] (int x, int y)
                         {
                           const int color = ((x - cases::sensor_left) & 1)
                                             + ((y - cases::sensor_top) & 1);
                           return std::array{ .045f, .72f, .18f }[color];
                         });
  const auto source = present (pinned_source::read (file));
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  auto original = decode_source (source);
  // XYZ to linear Rec.709 at D65, with R_camera = (R - .2 G) / .8
  original.facts.xyz_to_camera = { (3.24097f + .2f * .96924f) / .8f,
                                   (-1.53738f - .2f * 1.87597f) / .8f,
                                   (-.49861f - .2f * .04156f) / .8f,
                                   -.96924f,
                                   1.87597f,
                                   .04156f,
                                   .05563f,
                                   -.20398f,
                                   1.05697f };
  constexpr instance_id mosaic{ 2 }, exposure{ 3 }, crop{ 4 },
      calibration{ 5 };
  edit base = *initial_edit (original);
  base.working = DT_COLORSPACE_LIN_REC709;
  base.stack
      = { { instance_id{ 1 }, rawprepare_settings{ cases::unbalanced } },
          { mosaic, demosaic_settings{} },
          { exposure, exposure_settings{} },
          { crop, crop_settings{ .left = .1f, .right = .9f } },
          { calibration,
            ops::channelmixerrgb_settings{ scene_illuminant::custom } } };
  auto image = *checked (
      insert_default (base, { transfer, profile_gamma_settings{} }));
  check (image.stack[4].id == transfer && _style (base).working_start () == 5);
  const auto request = [&] (const edit &root, render_options options = {})
    {
      options.region = photo_bounds (root, original, options);
      return capture_request (decode_edit (encode_edit (cases::valid (root))),
                              resources, options);
    };
  const auto sample = [&] (const edit &root)
    { return evaluate_photo (request (root), original).pixels (30, 30, 0); };
  // .8 * .045 + .2 * .72 is middle gray. log of that mixture is .5,
  // whereas the mixture of the logs is .8 * .3 + .2 * .7 = .38
  _close (sample (base), .18, .0002);
  _close (sample (image), .38, .0002);
  const auto tiled
      = evaluate_tiled (request (image), original, memory_budget (128 << 20),
                        { .width = 29, .height = 23, .device = device });
  _close (tiled.pixels (30, 30, 0), .38, .0002);
  // the transfer can be followed immediately by output conversion. the red
  // code then rounds to 5/7 in sRGB or 3/7 in a linear delivery
  auto finished = image;
  constexpr instance_id poster{ 31 };
  finished.stack.back ()
      = { poster, ops::dither_settings{ ops::dither_method::posterize8 } };
  constexpr pixel_rect spot{ 15, 15, 1, 1 };
  render_options options{};
  options.purpose = render_purpose::export_file;
  options.grid = { .5 };
  options.measurements
      = { { measurement_kind::picker, measurement_space::input_rgb, spot,
            transfer, true },
          { measurement_kind::picker, measurement_space::working, spot,
            transfer },
          { measurement_kind::picker, measurement_space::delivery, spot,
            poster, true } };
  const auto srgb = request (finished, options);
  const auto exported = evaluate_photo (srgb, original);
  check (exported.output == srgb->delivery);
  const auto red = [&] (int i)
    {
      return std::get<picker_values> (exported.observations.at (i).values)
          .mean[0];
    };
  _close (red (0), .045);
  _close (red (1), .38, .0002);
  _close (red (2), 1.055 * std::pow (.38, 1 / 2.4) - .055, .0002);
  _close (exported.pixels (15, 15, 0), 5. / 7);
  options.measurements.clear ();
  finished.output.type = DT_COLORSPACE_LIN_REC709;
  const auto linear = request (finished, options);
  const auto delivered
      = evaluate_tiled (linear, original, memory_budget (128 << 20),
                        { .width = 11, .height = 13, .device = device });
  check (delivered.output == linear->delivery);
  _close (delivered.pixels (15, 15, 0), 3. / 7);
  check (make_cache_key (*linear, original)
         != make_cache_key (*srgb, original));

  const auto reordered = checked (move_instance (image, transfer));
  _close (sample (*reordered), .50, .0002);
  check (_style (*reordered)->stack.back ().id == transfer);
  auto disabled = image;
  disabled.stack[4].enabled = false;
  check (sample (disabled) == sample (base));

  // the style brings a mask producer before its transfer. the existing
  // calibration must stay between the transfer and the finishing edit
  edit style;
  style.stack = { { exposure, exposure_settings{ .ev = 1 } },
                  { transfer, profile_gamma_settings{}, true, mask_id{ 7 } },
                  { instance_id{ 31 }, defaults ("velvia") } };
  style.masks.emplace (mask_id{ 7 }, mask{ exposure, .5f });
  for (const auto *destination : { &base, &image })
    {
      const auto applied
          = checked (append_fragment (*destination, cases::fragment (style)));
      const auto &stack = applied->stack;
      check (stack[4].params.is<exposure_settings> ()
             && stack[5].params.is<profile_gamma_settings> ()
             && applied->masks.at (*stack[5].coverage).producer == stack[4].id
             && stack[6].id == calibration
             && stack[7].params.name == "velvia");
    }

  // the camera profile can move beyond the end of a requested prefix.
  // the resulting mask and the cache entry must move with it
  const auto mask_request = [&] (edit root)
    {
      root.masks.emplace (
          mask_id{ 2 },
          mask{ mosaic, threshold{ guide::candidate, channel::red, .1f } });
      return request (
          root, { .region = {}, .through = mosaic, .plane = mask_id{ 2 } });
    };
  const auto native = mask_request (image), converted = mask_request (base);
  check ((*evaluate_photo (native, original).plane) (30, 30) == 0);
  check ((*evaluate_photo (converted, original).plane) (30, 30) == 1);
  check (make_cache_key (*native, original)
         != make_cache_key (*converted, original));

  constexpr pixel_rect center{ 30, 30, 1, 1 };
  render_options pick;
  for (auto space :
       { measurement_space::input_rgb, measurement_space::working })
    pick.measurements.push_back (
        { measurement_kind::picker, space, center, transfer, true });
  const auto readings
      = evaluate_photo (request (image, pick), original).observations;
  _close (std::get<picker_values> (readings.at (0).values).mean[0], .045);
  _close (std::get<picker_values> (readings.at (1).values).mean[0], .18,
          .0002);

  // profile conversion changes the Rec.709 luminance from .537 to .567
  edit masked = image;
  masked.stack[4].coverage = mask_id{ 1 };
  mask_group bands;
  for (int i = 0; i < 32; ++i)
    {
      const mask_id id{ 2 + i };
      parametric band{ guide::input,
                       mask_channel::gray,
                       { .55f, .56f, .59f, .60f } };
      band.bands[1] = { { .60f, .61f, .64f, .65f }, true };
      masked.masks.emplace (id, mask{ transfer, band });
      bands.members.push_back ({ id, DT_MASKS_COMBINE_PRODUCT });
    }
  masked.masks.emplace (mask_id{ 1 }, mask{ transfer, bands });
  const memory_budget budget (8 << 20);
  tile_stats stats;
  const auto result
      = evaluate_tiled (request (masked), original, budget,
                        { .width = 32, .height = 32, .stats = &stats });
  check (stats.tiles > 1);
  _close (result.pixels (30, 30, 0), .38, .0002);
  render_options preview;
  preview.display = display_targets{ bind_target (image.output) };
  preview.channel = channel_view{ transfer, guide::input, mask_channel::gray };
  _close (
      (*evaluate_photo (request (masked, preview), original).channel) (30, 30),
      .56713, .0003);
  preview.channel->component = mask_channel::red;
  _close (
      (*evaluate_photo (request (masked, preview), original).channel) (30, 30),
      .045);

  auto probe_edit = image;
  probe_edit.stack[2].enabled = false;
  preview.channel = channel_view{ exposure, guide::input, mask_channel::red };
  const auto before = request (probe_edit, preview);
  const auto after = request (
      *checked (move_instance (probe_edit, exposure, calibration)), preview);
  _close ((*evaluate_photo (before, original).channel) (30, 30), .045);
  _close ((*evaluate_photo (after, original).channel) (30, 30), .38, .0002);
  check (make_cache_key (*before, original)
         != make_cache_key (*after, original));
  probe_edit.stack[2].params = defaults ("colorcontrast");
  const auto lab = request (probe_edit, preview);
  _close ((*evaluate_photo (lab, original).channel) (30, 30), .18, .0002);
  check (make_cache_key (*before, original)
         != make_cache_key (*lab, original));

  // a disabled transfer inside the output suffix reads working RGB
  auto off = *checked (move_instance (finished, transfer));
  off.output = base.output;
  off.stack.back ().enabled = false;
  preview.channel = channel_view{ transfer, guide::input, mask_channel::red };
  for (auto space : { measurement_space::input_rgb, measurement_space::working,
                      measurement_space::delivery })
    preview.measurements.push_back (
        { measurement_kind::picker, space, center, transfer, true });
  const auto output_sample = evaluate_photo (request (off, preview), original);
  const auto shown = (*output_sample.channel) (30, 30);
  _close (shown, std::pow ((3. / 7 + .055) / 1.055, 2.4), .0002);
  for (const auto &reading : output_sample.observations)
    _close (std::get<picker_values> (reading.values).mean[0],
            reading.request.space == measurement_space::delivery ? 3. / 7
                                                                 : shown);

  image.stack[2].params = exposure_settings{ .ev = 1 };
  _close (sample (image), .48, .0002);
  const auto prefix = [&] (const edit &root)
    { return request (root, { .region = {}, .through = exposure }); };
  _close (evaluate_photo (prefix (image), original).pixels (30, 30, 0), .36,
          .0002);
  disabled.stack[2].params = image.stack[2].params;
  check (make_cache_key (*prefix (image), original)
         != make_cache_key (*prefix (disabled), original));
  image.stack[4].opacity = .5f;
  _close (sample (image), .42, .0002);
  image.stack[4].coverage = mask_id{ 1 };
  image.masks.emplace (
      mask_id{ 1 },
      mask{ transfer, threshold{ guide::input, channel::red, .15f } });
  _close (sample (image), .36, .0002);
  image.masks.at (mask_id{ 1 }).value
      = threshold{ guide::candidate, channel::red, .15f };
  _close (sample (image), .42, .0002);
  image = *checked (
      insert_default (base, { transfer, profile_gamma_settings{} }));
  image.color.profile = DT_COLORSPACE_LIN_REC709;
  _close (sample (image), .3);
  const auto icc = builtin_icc (DT_COLORSPACE_SRGB);
  resources.assets.emplace (icc.id (), icc);
  image.color = { DT_COLORSPACE_FILE, icc.id () };
  _close (sample (image), std::pow ((.3 + .055) / 1.055, 2.4), .0003);
  image.color = {};
  image.stack.insert (
      image.stack.begin () + 2,
      { instance_id{ 12 }, overlay_settings{ { {}, mosaic } } });
  _close (sample (image), .38, .0002);
  image.stack.push_back (
      { instance_id{ 13 }, overlay_settings{ { {}, mosaic } } });
  _close (sample (image), .18, .0002);
  image.stack.pop_back ();
  resources.revisions.emplace (revision_id{ 4 }, cases::valid (base));
  image.stack[2].params = overlay_settings{ { revision_id{ 4 }, mosaic } };
  _close (sample (image), .5, .0002);
  // a disabled external layer can still supply a mask. its prefix ends
  // before the transfer of the other revision
  image.stack[2].enabled = false;
  image.stack[5].coverage = mask_id{ 2 };
  image.masks.emplace (
      mask_id{ 2 }, mask{ image.stack[2].id,
                          threshold{ guide::candidate, channel::red, .1f } });
  _close (sample (image), .38, .0002);
  resources.revisions.insert_or_assign (revision_id{ 4 }, _style (base));
  _close (sample (image), .38, .0002);
}

static void
_four_color (const cases::profile &paths)
{
  const auto file = paths.output / "four.dng";
  cases::write_sensor (file, { input_kind::four_color });
  const auto source = present (pinned_source::read (file));
  const auto original = decode_source (source);
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  auto image = *initial_edit (original);
  image.working = DT_COLORSPACE_LIN_REC2020;
  image.stack
      = { { instance_id{ 1 },
            rawprepare_settings{ { { 2, 1, 4 / 3.f, 1.6f } } } },
          { instance_id{ 2 }, default_demosaic (input_kind::four_color) },
          { transfer, profile_gamma_settings{} } };
  const auto result
      = evaluate_photo (capture_request (cases::valid (image), resources,
                                         { photo_bounds (image, original) }),
                        original);
  // independent VNG and pseudoinverse sample from RAW_LAYOUT/layouts.cc:365.
  // log in Rec.709 first, then the red row of Rec.709 to Rec.2020
  const auto log = [] (double x) { return .5 + .1 * std::log2 (x / .18); };
  _close (result.pixels (20 - cases::sensor_left, 20 - cases::sensor_top, 0),
          .627404 * log (.569665) + .329283 * log (1.449249)
              + .043313 * log (.048943),
          .0005);
}

static void
_jpeg (const cases::profile &paths)
{
  const auto path = paths.output / "middle.jpg";
  auto *file = std::fopen (path.c_str (), "wb");
  check (file != nullptr);
  jpeg_compress_struct out{};
  jpeg_error_mgr error{};
  out.err = jpeg_std_error (&error);
  jpeg_create_compress (&out);
  jpeg_stdio_dest (&out, file);
  out.image_width = out.image_height = 8;
  out.input_components = 1;
  out.in_color_space = JCS_GRAYSCALE;
  jpeg_set_defaults (&out);
  jpeg_set_quality (&out, 100, TRUE);
  jpeg_start_compress (&out, TRUE);
  std::array<JSAMPLE, 8> gray;
  gray.fill (118);
  while (out.next_scanline < out.image_height)
    {
      auto *row = gray.data ();
      check (jpeg_write_scanlines (&out, &row, 1) == 1);
    }
  jpeg_finish_compress (&out);
  jpeg_destroy_compress (&out);
  check (!std::fclose (file));

  const auto source = present (pinned_source::read (path));
  const auto original = decode_source (source);
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto base = initial_edit (original);
  check (base->stack.empty ());
  const auto image = _style (*base);
  check (image.working_start () == 0);
  render_options options{ .region = original.rgb ().bounds () };
  options.measurements.push_back (
      { measurement_kind::picker, measurement_space::input_rgb, options.region,
        image->stack.front ().id, true });
  const auto result
      = evaluate_photo (capture_request (image, resources, options), original);
  const auto linear = std::pow ((118 / 255. + .055) / 1.055, 2.4);
  _close (std::get<picker_values> (result.observations.at (0).values).mean[0],
          linear, .0002);
  _close (result.pixels (1, 1, 0), .5 + .1 * std::log2 (linear / .18), .0002);
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _curves (device);
  _raw (paths, device);
  _four_color (paths);
  _jpeg (paths);
}
