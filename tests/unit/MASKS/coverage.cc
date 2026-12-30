/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/coverage.h"
#include "codecs/input.h"
#include "codecs/render_assets.h"
#include "ir/edit_codec.h"
#include "ops/exposure/settings.h"
#include "runtime/frame_output.h"
#include "runtime/tiles.h"
#include "session/edit_action.h"
#include "session/edited_export.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/host.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <cstdio>
#include <source_location>
#include <tiffio.h>

using namespace dt;

static void
_check (bool condition,
        std::source_location site = std::source_location::current ())
{
  if (!condition)
    {
      std::fprintf (stderr, "check failed at %s:%u\n", site.file_name (),
                    site.line ());
      std::abort ();
    }
}

static void
_close (float a, float b, float eps = .00003f,
        std::source_location site = std::source_location::current ())
{
  if (!(std::abs (a - b) <= eps))
    std::fprintf (stderr, "%g != %g\n", a, b);
  _check (std::abs (a - b) <= eps, site);
}

static void
_same (const image_buffer &a, const image_buffer &b, float eps = .00003f)
{
  _check (a.bounds () == b.bounds () && a.format () == b.format ()
          && a.grid () == b.grid ());
  const auto r = a.bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < a.channels (); ++c)
        {
          if (!(std::abs (a (x, y, c) - b (x, y, c)) <= eps))
            std::fprintf (stderr, "first mismatch (%d, %d, %d)\n", x, y, c);
          _close (a (x, y, c), b (x, y, c), eps);
        }
}

static bool
_rejected (auto test)
{
  try
    {
      test ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (32 * 1024 * 1024);
  const pixel_rect bounds{ 7, 11, 41, 31 };
  const sample_format rgba{ color_model::rgb, channel_role::alpha };
  auto input = image_buffer::allocate (bounds, rgba),
       candidate = image_buffer::allocate (bounds, rgba);
  constexpr instance_id creator{ 12 }, consumer{ 13 };
  constexpr mask_id left{ 1 }, right{ 2 }, group{ 3 }, object{ 4 }, empty{ 5 };
  for (int y = 11; y < 42; ++y)
    for (int x = 7; x < 48; ++x)
      {
        input (x, y, 0) = (x - 7) / 40.f;
        candidate (x, y, 0) = (x < 27 ? 0.f : 1.f);
        for (int c : { 1, 2 })
          input (x, y, c) = candidate (x, y, c) = .2f;
        input (x, y, 3) = candidate (x, y, 3) = .3125f;
      }
  auto plane = [&] (const mask &part)
    {
      auto expected
          = cases::make_coverage (part, input, &candidate, {}).value ();
      if (device != backend::cpu)
        {
          const auto actual = run_device (
              device, budget, {},
              [&] (device_chain &chain)
                {
                  return make_coverage (chain, part, input, &candidate, {})
                      .value ();
                });
          _check (actual.stats.target == device
                  && actual.stats.downloaded == 41 * 31 * sizeof (float));
          _same (actual.pixels, expected, .00025f);
        }
      return expected;
    };
  const ellipse e{ { .5f, .5f }, 4.f / 31, 2.f / 31, 0, 2.f / 31 };
  const auto oval = plane ({ creator, e });
  _close (oval (27, 26), 1);
  _close (oval (27, 30), 0);
  _close (oval (32, 26), (11.f / 20) * (11.f / 20));
  const gradient slope{ { .5f, .5f }, 0, 5.f / 31 };
  const auto ramp = plane ({ creator, slope });
  _close (ramp (27, 21), 1);
  _close (ramp (27, 26), .5f);
  _close (ramp (27, 31), 0);
  const auto curved
      = plane ({ creator, gradient{ { .5f, .5f }, 0, 5.f / 31, .5f, true } });
  _close (curved (27, 21), .5f + .5f * std::erf (1.f));
  _check (curved (37, 26) < .5f);

  const stroke paint{ { { { .25f, .5f }, .05f, 1.f, .25f },
                        { { .75f, .5f }, .15f, 1.f, .75f } } };
  const auto pressure = plane ({ creator, paint });
  _close (pressure (27, 26), .5f);
  _close (pressure (17, 29), 0);
  _close (pressure (37, 29), .5f + 10.f / 41);
  // midway along the line the radius is 8, hardness and density are .5
  stroke taper{ { { { .25f, .5f }, 6.f / 31, .25f, .25f },
                  { { .75f, .5f }, 10.f / 31, .75f, .75f } } };
  for (bool linear : { false, true })
    {
      taper.linear_falloff = linear;
      _close (plane ({ creator, taper }) (27, 32), linear ? .25f : .125f);
      auto hard = taper;
      for (auto &k : hard.knots)
        k.hardness = 1;
      const auto solid = plane ({ creator, hard });
      _close (solid (27, 34), .5f);
      _close (solid (27, 35), 0);
    }
  const auto dot = plane ({ creator, stroke{ { { { .5f, .5f }, .06f } } } });
  _close (dot (27, 26), 1);
  _close (dot (30, 26), 0);
  stroke path{ { { { .25f, .25f }, 0 },
                 { { .75f, .25f }, 0 },
                 { { .75f, .75f }, 0 },
                 { { .25f, .75f }, 0 } },
               true };
  auto square = plane ({ creator, path });
  _close (square (27, 26), 1);
  _close (square (11, 26), 0);
  path.knots[0].out = { .25f, .8f };
  path.knots[1].in = { .75f, .8f };
  _close (plane ({ creator, path }) (27, 26), 0);

  parametric band{ guide::input, mask_channel::red, { .1f, .3f, .6f, .8f } };
  const auto red = plane ({ creator, band });
  _close (red (7, 26), 0);
  _close (red (15, 26), .5f);
  _close (red (27, 26), 1);
  _close (red (35, 26), .5f);
  band.bands[1] = { { .5f, .5f, 1, 1 }, true };
  _close (plane ({ creator, band }) (15, 26), 0);
  _close (plane ({ creator, band }) (35, 26), .5f);
  band.bands[1].invert = true;
  _close (plane ({ creator, band }) (15, 26), .5f);
  _close (plane ({ creator, band }) (35, 26), 0);
  band.bands[1] = band.bands[0];
  band.bands[0].enabled = false;
  _close (plane ({ creator, band }) (27, 26), 0);
  band.bands[1].limits = { 0, 0, 1, 1 };
  _close (plane ({ creator, band }) (7, 26), 1);
  for (const auto c :
       { mask_channel::gray, mask_channel::saturation, mask_channel::jz,
         mask_channel::cz, mask_channel::lab_a, mask_channel::lab_hue })
    plane ({ creator,
             parametric{ guide::input, c, { -.25f, .1f, .45f, .85f } } });
  // at x=15 R=G=B=.2, so the Lab hue must be the neutral endpoint even after a
  // device conversion
  const auto neutral = plane (
      { creator,
        parametric{ guide::input, mask_channel::lab_hue, { .9f, 1, 1, 1 } } });
  _close (neutral (15, 11), 1);
  // a raised black point can differ from gray by less than the rounding
  // of the Lab conversion. a resolved tint still has a hue
  for (int x : { 15, 16 })
    {
      input (x, 11, 0) = x == 15 ? .000201365f : .00021f;
      input (x, 11, 1) = .000201358f;
      input (x, 11, 2) = .000201357f;
    }
  const auto shadows = plane (
      { creator,
        parametric{ guide::input, mask_channel::lab_hue, { .9f, 1, 1, 1 } } });
  _close (shadows (15, 11), 1);
  _close (shadows (16, 11), 0);
  for (int x : { 15, 16 })
    {
      input (x, 11, 0) = (x - 7) / 40.f;
      input (x, 11, 1) = input (x, 11, 2) = .2f;
    }

  mask softened{ creator, threshold{ guide::candidate, channel::red, .5f } };
  softened.refine.feather = 2;
  auto by_input = plane (softened);
  softened.refine.from = guide::candidate;
  auto by_output = plane (softened);
  _check (by_output (27, 26) > by_input (27, 26) + .05f);
  _check (_rejected (
      [&] { cases::make_coverage (softened, input, nullptr, {}); }));
  softened.refine.blur = 1.5f;
  softened.refine.brightness = .05f;
  softened.refine.contrast = .2f;
  auto before = plane (softened);
  softened.refine.feather_first = false;
  auto after = plane (softened);
  _check (std::abs (before (27, 26) - after (27, 26)) > .005f);
  _close (plane ({ creator, .4f, 1, false, true, { .blur = 2.f } }) (27, 26),
          .4f);
  plane ({ creator, .8f, 1, false, true, { .details = -.2f } });

  coverage_planes children{ { left, plane ({ creator, .75f }) },
                            { right, plane ({ creator, .25f }) },
                            { empty, {} } };
  mask folded{ creator,
               mask_group{
                   { empty, DT_MASKS_COMBINE_MAXIMUM },
                   { left, DT_MASKS_COMBINE_REPLACE, true, .5f },
                   { right, DT_MASKS_COMBINE_DIFFERENCE, true, .5f, true } },
               .75f, true };
  const float expected = .75f * (1 - .375f * (1 - .375f));
  _close (
      cases::make_coverage (folded, input, nullptr, children).value () (7, 11),
      expected);
  _check (
      _rejected ([&] { cases::make_coverage (folded, input, nullptr, {}); }));

  // a mode acts on linear light without a limit, and alpha stays
  instance op{ creator, exposure_settings{ 1 }, true, left,
               1,       DEVELOP_BLEND_RGB_G };
  const auto green = cases::blend_scene (input, candidate, op, children);
  for (int c = 0; c < 4; ++c)
    _close (green (27, 26, c),
            c == 1 ? std::lerp (input (27, 26, 1), candidate (27, 26, 1),
                                children.at (left).value () (27, 26))
                   : input (27, 26, c));

  const pinned_source source (std::array<std::uint8_t, 1>{ 81 });
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  facts.working = DT_COLORSPACE_LIN_REC709;
  const decoded_image original{ source.id (), facts, input };
  edit image{};
  image.working = facts.working;
  image.source = source.id ();
  image.stack = { { creator, exposure_settings{ 1 }, false },
                  { consumer, exposure_settings{ .5 }, true, group } };
  image.masks = { { left, { creator, e } },
                  { right, { creator, paint } },
                  { empty, { creator, mask_group{} } },
                  { group, folded },
                  { object, { creator, asset_id{ { 55 } } } },
                  { mask_id{ 6 }, { creator, slope } },
                  { mask_id{ 7 }, { creator, path } },
                  { mask_id{ 8 }, { creator, band } } };
  auto &root = image.masks.at (group);
  std::get<mask_group> (root.value)
      .members.push_back ({ object, DT_MASKS_COMBINE_SCREEN, false });
  root.name = "subject";
  root.refine = { .from = guide::candidate, .feather = 1 };
  _check (*decode_edit (encode_edit (cases::valid (image))) == image);
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  auto capture = [&]
    { return capture_request (cases::valid (image), resources, { bounds }); };
  _check (
      _rejected ([&] { resolve_authored (cases::valid (image), resources); }));
  auto compare = [&] (bool whole)
    {
      const auto request = capture ();
      const auto reference = evaluate_photo (request, original);
      tile_stats stats;
      const auto tiled = evaluate_tiled (request, original, budget,
                                         { 13, 9, false, &stats, device });
      _check (stats.whole_frame == whole);
      if (!whole && device != backend::cpu)
        _check (stats.device_tiles == stats.tiles && stats.retry_code == 0);
      _same (tiled.pixels, reference.pixels, .00025f);
    };
  compare (false);
  root.refine.blur = 2.f;
  compare (true);
  root.refine = {};
  auto policy = encode_raster (oval);
  resources.assets.emplace (policy.id (), policy);
  image.masks.at (object).value = policy.id ();
  std::get<mask_group> (root.value).members.back ().enabled = true;
  compare (false);
  root.enabled = false;
  _check (capture ()->closure.resources.assets.empty ());
  _check (resolve_authored (cases::valid (image), resources)
              .resources.assets.size ()
          == 1);
  root.enabled = true;
  image.masks.at (mask_id{ 8 }).value
      = parametric{ guide::input, mask_channel::red, { 1, 0, .4f, 1 } };
  _check (!validate_order (image));

  cases::write_bayer (paths.home / "sensor.dng");
  const auto bayer = pinned_source::read (paths.home / "sensor.dng").value ();
  const auto decoded = decode_source (bayer);
  edit raw = *initial_edit (decoded);
  resources.originals.emplace (bayer.id (), bayer);
  mask sensor_selection{ raw.stack[2].id, parametric{ guide::candidate,
                                                      mask_channel::gray,
                                                      { -.5f, 0, 1, 2 } } };
  sensor_selection.refine.details = .5;
  raw.masks.emplace (group, sensor_selection);
  raw.stack.back ().coverage = group;
  render_options sensor_options{ photo_bounds (raw, decoded) };
  sensor_options.plane = group;
  const auto shot
      = capture_request (cases::valid (raw), resources, sensor_options);
  const auto sensor_plane = evaluate_photo (shot, decoded);
  _check (sensor_plane.plane && !sensor_plane.detail);
  _same (*sensor_plane.plane,
         *evaluate_tiled (shot, decoded, budget, { 2, 2 }).plane);
  auto with_detail = sensor_options;
  with_detail.detail = true;
  const auto detailed
      = capture_request (cases::valid (raw), resources, with_detail);
  const auto both = evaluate_photo (detailed, decoded);
  _check (both.detail.has_value ());
  _same (*both.plane, *sensor_plane.plane);

  const auto file = paths.home / "original.tif";
  cases::write_chart (file);
  const auto chart = pinned_source::read (file).value ();
  image = {};
  image.source = chart.id ();
  resources.originals.emplace (chart.id (), chart);
  image.stack = { { creator, exposure_settings{}, true, left } };
  image.masks.emplace (left,
                       mask{ creator, ellipse{ { .5f, .5f }, .1f, .1f } });
  render_options options{ { 0, 0, 5, 3 } };
  options.plane = left;
  export_output output{ paths.output / "mask.tif" };
  output.mask_name = "subject";
  auto job = pin_export (cases::valid (image), resources, options, output);
  _check (deliver_file (job).status == file_status::delivered);
  std::unique_ptr<TIFF, decltype (&TIFFClose)> tiff (
      TIFFOpen (output.path.c_str (), "r"), TIFFClose);
  char *name = nullptr;
  float row[5];
  _check (tiff && TIFFReadDirectory (tiff.get ())
          && TIFFGetField (tiff.get (), TIFFTAG_PAGENAME, &name));
  _check (std::string_view (name) == "subject"
          && TIFFReadScanline (tiff.get (), row, 1) >= 0);
  _close (row[2], 1);
  _close (row[1], 0);

  // the yellow tint adds exactly the exported coverage to red and
  // green relative to blue, regardless of the gray behind it
  options.display = display_targets{ bind_target (image.output) };
  options.show_mask = true;
  const auto preview
      = capture_request (cases::valid (image), resources, options);
  const auto rendered
      = evaluate_photo (preview, decode_original (image, resources));
  const auto overlay = encode_frame (make_frame (*preview, rendered));
  for (int y = 0; y < 3; ++y)
    {
      _check (TIFFReadScanline (tiff.get (), row, y) >= 0);
      for (int x = 0; x < 5; ++x)
        {
          _close (overlay (x, y, 0) - overlay (x, y, 2), row[x]);
          _close (overlay (x, y, 1) - overlay (x, y, 2), row[x]);
        }
    }
}
