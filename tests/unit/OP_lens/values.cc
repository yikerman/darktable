/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/dng.h"
#include "codecs/lens_correction.h"
#include "ir/edit_codec.h"
#include "ops/lens/calibration.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/profile.h"
#include <exiv2/exiv2.hpp>
#include <numbers>

using namespace dt;
using namespace dt::ops;
using cases::check;

static void
_camera (const std::filesystem::path &fixtures)
{
  const auto sony = decode_source (
      present (pinned_source::read (fixtures / "hlrecovery.arw")));
  const auto &a = sony.facts;
  check (std::abs (a.focal_length - 8.8f) < .01f
         && std::abs (a.aperture - 5.6f) < .01f);
  // 11 distortion and 16 shading knots fail the consistency check in
  // common/exif.cc:1741. use the fixed lens profile instead
  check (std::holds_alternative<std::monostate> (a.correction));
  const auto fallback = resolve_lens ({}, a, a.active);
  check (fallback.method == lens_method::lensfun && !fallback.lens.empty ());
  const auto fuji = decode_source (
      present (pinned_source::read (fixtures / "mire1-xtrans.raf")));
  const auto &b = fuji.facts;
  check (b.focal_length == 16 && std::abs (b.aperture - 3.6f) < .01f);
  check (std::holds_alternative<fuji_lens> (b.correction));
  check (resolve_lens ({}, b, b.active).method == lens_method::metadata);
  check (std::get<fuji_lens> (b.correction).knots.size () == 9);
  check (fuji.metadata.at ("lens") == b.lens && !b.lens.empty ());
}

static void
_decoders ()
{
  Exiv2::ExifData exif;
  exif["Exif.Image.0x7037"].setValue ("3 100 100");
  exif["Exif.Image.0x7032"].setValue ("3 2 2 2");
  exif["Exif.Image.0x7035"].setValue ("6 1 1 1 2 2 2");
  lens_correction out;
  read_lens_correction (exif, out);
  check (std::holds_alternative<std::monostate> (out));
  exif["Exif.Image.0x7037"].setValue ("3 100 100 100");
  read_lens_correction (exif, out);
  check (std::holds_alternative<sony_lens> (out));
  check (std::get<sony_lens> (out).knots.back ().blue == 2);

  std::vector<std::uint8_t> opcode;
  const auto word = [&] (std::uint32_t v)
    {
      for (int bit = 24; bit >= 0; bit -= 8)
        opcode.push_back (v >> bit);
    };
  const auto number = [&] (double v)
    {
      const auto bits = std::bit_cast<std::uint64_t> (v);
      word (bits >> 32);
      word (bits);
    };
  for (auto v : { 2, 1, 0x01030000, 1, 68, 1 })
    word (v);
  for (auto v : { 1., .125, 0., 0., 0., 0., .5, .5 })
    number (v);
  for (auto v : { 3, 0x01030000, 1, 56 })
    word (v);
  for (auto v : { .25, 0., 0., 0., 0., .5, .5 })
    number (v);
  input_facts f{};
  read_post_gain (f, opcode, {});
  const auto &dng = std::get<dng_lens> (f.correction);
  check (dng.warp.size () == 1 && dng.warp[0][1] == .125f
         && dng.vignette.value ()[0] == .25f);
  opcode[15] = 0;
  check (cases::rejects ([&] { read_post_gain (f, opcode, {}); }));
  opcode[15] = 1;
  opcode.pop_back ();
  check (cases::rejects ([&] { read_post_gain (f, opcode, {}); }));
}

static lens_settings
_database (pixel_rect bounds)
{
  lens_settings p;
  p.camera = { "Canon", "Canon EOS 5D Mark II" };
  check (!lens_cameras (p.camera.model).empty ());
  const auto matches = lens_models (p.camera, "Canon EF 50mm");
  const auto first = std::ranges::find (matches, "Canon EF 50mm f/1.4 USM",
                                        &lens_match::model);
  check (first != matches.end () && matches.size () >= 2);
  check (select_lens (p, *first, bounds));
  check (p.focal == 50 && p.lens == first->model);
  p.camera.variant = "second body";
  check (!select_lens (p, *first, bounds));
  p.camera = { "Nikon", "Nikon D750" };
  const auto before = p;
  check (!select_lens (p, matches.front (), bounds)
         && !select_lens (p, matches.back (), bounds) && p == before);
  check (!lens_models ({ "", "missing body" }, "Canon EF 50mm").empty ());
  const auto all = lens_models ({});
  check (std::ranges::count (all, first->model, &lens_match::model) == 1);
  p.camera = first->camera;
  p.method = lens_method::lensfun;
  p.aperture = 1.4;
  p.distance = 1000;
  p.scale = 1;
  return p;
}

int
main (int argc, char **argv)
{
  const cases::profile paths;
  if (argc == 3)
    {
      _camera (argv[2]);
      return 0;
    }
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _decoders ();
  constexpr pixel_rect r{ -9, 7, 120, 80 };
  auto input
      = image_buffer::allocate (r, { color_model::rgb, channel_role::alpha });
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      {
        input (x, y, 0) = 1;
        input (x, y, 1) = -.5f;
        input (x, y, 2) = 2;
        input (x, y, 3) = .25f;
      }
  input_facts f{};
  f.active = f.full = r;
  auto context = cases::context_of (input);
  context.frame.facts = &f;
  const auto run
      = [&] (lens_settings p, pixel_rect window = { -9, 7, 120, 80 })
    {
      auto ctx = context;
      ctx.window = tag<space::output> (window);
      const auto op = present (bind_operation (p));
      const auto required = op.needs (ctx.frame, ctx.window);
      const auto result = run_operation (input.crop (required), op, ctx,
                                         target, memory_budget (4 << 20));
      check (result.stats.target == target);
      if (ctx.frame.monitor_codes)
        check (result.stats.submitted == 1 && !result.stats.retry_code
               && (target == backend::cpu
                   || (result.stats.uploaded && result.stats.downloaded)));
      return result.pixels;
    };
  const auto close
      = [] (float v, double expected,
            std::source_location at = std::source_location::current ())
    { check (std::abs (v - expected) < 2e-5, at); };
  const auto saved = [&] (lens_settings p)
    {
      cases::labels photo (6, 5);
      const auto edit = photo.photo ({ { instance_id{ 1 }, p } });
      check (*decode_edit (encode_edit (cases::valid (edit))) == edit);
    };
  check (!operation ("lens").initial && operation ("lens").presets.empty ());
  lens_settings p;
  check (cases::same (run (p), input, 0));
  p.method = lens_method::metadata;
  check (resolve_lens (p, f, r).method == lens_method::lensfun);
  p.method = lens_method::manual;
  p.v_radius = 0;
  p.v_strength = .6f;
  p.v_steepness = .75f;
  const auto manual = run (p);
  saved (p);
  for (auto [x, y] :
       { std::pair{ 51, 47 }, { -9, 47 }, { 51, 7 }, { -9, 7 }, { 110, 86 } })
    {
      const auto u = std::hypot (x - 51., y - 47.) / std::hypot (60., 40.);
      const double gain = 1 + .9 * (1 - std::tanh (1 - u) / std::tanh (1.));
      close (manual (x, y, 0), gain);
      close (manual (x, y, 1), -.5 * gain);
      close (manual (x, y, 2), 2 * gain);
      close (manual (x, y, 3), .25);
    }
  const auto preview = [&] (const lens_settings &settings, pixel_rect window)
    {
      const auto expected = run (settings, window);
      const auto op = present (bind_operation (settings));
      const typed_settings eye (lens_view{});
      auto ctx = context;
      ctx.view = ctx.frame.view = &eye;
      ctx.window = tag<space::output> (window);
      const auto source = input.crop (op.needs (ctx.frame, ctx.window));
      const auto selected
          = run_device (target, memory_budget (4 << 20), {},
                        [&] (device_chain &chain)
                          {
                            std::optional<image_buffer> plane;
                            ctx.raster = &plane;
                            const auto photo
                                = apply_operation (chain, source, op, ctx);
                            chain.complete (photo);
                            check (cases::same (photo, expected, 2e-5f));
                            return plane.value ();
                          });
      check (selected.stats.target == target && !selected.stats.retry_code);
      return selected.pixels;
    };
  const auto gain = preview (p, r);
  close (gain (-9, 7), .45);
  close (gain (51, 47), 0);
  const pixel_rect tile{ 19, 16, 21, 17 };
  check (cases::same (run (p, tile), manual.crop (tile), 1e-6));
  f.exif_orientation = 6;
  close (run (p) (110, 7), 1.9);
  f.exif_orientation = 1;
  p = { .camera = { "", "cr" }, .lens = "|t" };
  check (cases::same (run (p), input, 0));
  p = _database (r);
  saved (p);
  auto missing = p;
  missing.lens_maker = "another maker";
  check (cases::same (run (missing), input, 0));
  p.modify_flags = 2;
  const auto brighter = run (p);
  check (brighter (-9, 7) > brighter (-9, 47)
         && brighter (-9, 47) > brighter (51, 47));
  close (brighter (-9, 7, 3), .25);
  p.inverse = lens_mode::distort;
  const auto darker = run (p);
  check (darker (-9, 7) < darker (51, 47));
  close (brighter (-9, 7) * darker (-9, 7), 1);
  p.inverse = lens_mode::correct;
  p.tca_override = true;
  p.tca_r = 1.009f;
  p.tca_b = .991f;
  p.modify_flags = 1;
  const auto cal = lens_calibration (p, context.frame);
  const auto coords = cal.coordinates ({ 87, 47 });
  check (coords[0] > coords[2] && coords[2] > coords[4]);
  p.modify_flags = 7;
  auto panoramic = p;
  panoramic.target_geom = lens_target::panoramic;
  panoramic.scale = .7f;
  for (int target_geom = 0; target_geom < 8; ++target_geom)
    {
      p.target_geom = lens_target (target_geom);
      const auto transform
          = present (bind_operation (p)).geometry (context.frame);
      for (auto point : { pixel_point{ 10, 10 }, pixel_point{ 58, 42 },
                          pixel_point{ 85, 66 } })
        {
          const auto back = transform.forward (
              transform.reverse (tag<space::output> (point)));
          check (std::hypot (back.x - point.x, back.y - point.y) < .001);
        }
    }
  p.target_geom = lens_target::rectilinear;
  for (auto filter : { lens_filter::bicubic, lens_filter::bilinear,
                       lens_filter::lanczos2, lens_filter::lanczos3 })
    {
      p.interpolation = filter;
      check (cases::same (run (p, tile), run (p).crop (tile), 2e-5f));
    }
  f.decoder = image_decoder::monochrome;
  check (resolve_lens (p, f, r).modify_flags == 6);
  f.decoder = image_decoder::tiff;
  p = {};
  f.correction = dng_lens{ .vignette = std::array{ .5f, 0.f, 0.f, 0.f, 0.f } };
  const auto embedded = run (p);
  close (embedded (-9, 7), 1.5);
  close (embedded (51, 47), 1);
  close (embedded (-9, 7, 3), .25);
  p.method = lens_method::metadata;
  p.cor_vig_ft = 2;
  close (run (p) (-9, 7), 2);
  saved (p);
  p.cor_vig_ft = 1;
  f.correction = fuji_lens{ { { .5f, 0, 0, 0, 80 }, { 1, 0, 0, 0, 50 } } };
  close (run (p) (-9, 7), 2);
  close (run (p) (51, 47), 1);
  f.correction
      = sony_lens{ { { .5f, 0, 0, 0, 8192 }, { 1.5f, 0, 0, 0, 8192 } } };
  close (run (p) (-9, 7), std::numbers::sqrt2);
  p.scale_md = 1.3f;
  f.correction = dng_lens{ .warp = { { 1, .15f, 0, 0 } } };
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      input (x, y, 1) = (x - r.x) / 120.f;
  const auto check_warp = [&]
    {
      const auto op = present (bind_operation (p));
      const auto transform = op.geometry (context.frame);
      const auto point = transform.reverse ({ 80, 32 });
      const auto again = transform.forward (point);
      check (std::hypot (again.x - 80, again.y - 32) < .001);
      close (run (p) (80, 32, 1), (point.x - r.x) / 120);
      auto plane = image_buffer::allocate (
          r, { color_model::none, channel_role::coverage });
      for (int y = r.y; y < r.y + r.height; ++y)
        for (int x = r.x; x < r.x + r.width; ++x)
          plane (x, y) = input (x, y, 1);
      const auto coverage = run_operation (plane, op, context, target,
                                           memory_budget (4 << 20));
      close (coverage.pixels (80, 32), (point.x - r.x) / 120);
      check (cases::same (run (p, tile), run (p).crop (tile), 1e-5f));
    };
  check_warp ();
  check (p.interpolation == lens_filter::preference);
  input (80, 32, 0) = 0;
  const auto bicubic = run (p);
  context.filters.warp = pixel_filter::bilinear;
  const auto linear = run (p);
  check (!cases::same (linear, bicubic, 1e-5f));
  p.interpolation = lens_filter::bicubic;
  saved (p);
  check (cases::same (run (p), bicubic, 0));
  p.interpolation = lens_filter::bilinear;
  check (cases::same (run (p), linear, 0));
  context.filters = {};
  p.interpolation = lens_filter::preference;
  f.correction = panasonic_lens{ .05f, 0, 0, 1 };
  check_warp ();
  f.correction
      = olympus_lens{ { -.12f, .03f, 0, 1 }, { .002f, 0, 0, -.002f, 0, 0 } };
  check_warp ();
  p.modify_flags = 0;
  check (cases::same (run (p), input, 0));

  // an affine ramp identifies the sampled point under bilinear filtering
  const auto ramp
      = [] (double x, double y) { return (x + 9 + .5 * (y - 7)) / 160; };
  auto mask = image_buffer::allocate (
      r, { color_model::none, channel_role::coverage });
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      {
        mask (x, y) = ramp (x, y);
        for (int c = 0; c < 3; ++c)
          input (x, y, c) = mask (x, y) + .01f * c;
        input (x, y, 3) = .5f * mask (x, y);
      }
  const pixel_rect edge{ 80, 31, 31, 24 };
  const auto passthrough = [&] (lens_settings settings)
    {
      settings.interpolation = lens_filter::bilinear;
      settings.modify_flags = 5;
      const auto ordinary = run (settings, edge);
      settings.modify_flags = 7;
      context.frame.monitor_codes = true;
      const auto codes = run (settings, edge);
      check (cases::same (codes, run (settings).crop (edge), 2e-5f));
      const auto op = present (bind_operation (settings));
      const auto coverage
          = run_operation (mask, op, context, target, memory_budget (4 << 20));
      context.frame.monitor_codes = false;
      const auto point = op.geometry (context.frame).reverse ({ 87, 47 });
      close (codes (87, 47), ramp (point.x, point.y));
      for (int y : { 33, 46, 47 })
        for (int x : { 86, 87, 103, 107 })
          {
            const auto green = ordinary (x, y, 1) - .01f;
            for (int c = 0; c < 3; ++c)
              close (codes (x, y, c), green + .01 * c);
            close (codes (x, y, 3), .5 * green);
          }
      check (std::abs (ordinary (87, 47, 0) - codes (87, 47, 0)) > 1e-4f);
      close (coverage.pixels (87, 47), codes (87, 47));
      close (coverage.pixels (107, 47), 0);
      return codes;
    };
  f.correction
      = dng_lens{ .warp
                  = { { 1.25f, 0, 0, 0 }, { 1, 0, 0, 0 }, { .75f, 0, 0, 0 } },
                  .vignette = std::array{ .5f, 0.f, 0.f, 0.f, 0.f } };
  // red fixes the normalization at 1.25, so green scales by 1 / (1.25 * .7)
  const auto codes
      = passthrough ({ .method = lens_method::metadata, .scale_md = .7f });
  close (codes (86, 33), ramp (91, 31));
  close (codes (87, 47), ramp (51 + 36 * 8. / 7, 47));
  close (codes (103, 47), ramp (110, 47));
  close (codes (107, 47), ramp (110, 47));
  passthrough (panoramic);

  // a unit green channel reveals the gain after its subpixel displacement
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      input (x, y, 1) = 1;
  const auto projected = [&] (lens_settings settings)
    {
      settings.interpolation = lens_filter::bilinear;
      settings.v_radius = 0;
      settings.v_strength = settings.v_steepness = 1;
      settings.modify_flags = 7;
      const auto shown = preview (settings, edge);
      check (cases::same (shown, preview (settings, r).crop (edge), 2e-5f));
      settings.modify_flags = 5;
      const auto unshaded = run (settings, edge);
      for (int x : { 86, 87, 103, 107 })
        close (shown (x, 47), (unshaded (x, 47, 1) - 1) / 2);
      return shown;
    };
  const auto mapped
      = projected ({ .method = lens_method::metadata, .scale_md = .7f });
  // the projected green center is beyond the image. extend the last
  // sample at x=110 even though inherited coverage there would be zero
  const auto radius = 59 / std::hypot (60., 40.);
  close (mapped (107, 47), 1 - std::tanh (1 - radius) / std::tanh (1.));
  projected (panoramic);
  panoramic.inverse = lens_mode::distort;
  projected (panoramic);
}
