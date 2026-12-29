/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "ops/enlargecanvas/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "runtime/cache.h"
#include "tests/unit/UPGRADE/sample.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("composite failed at line "
                              + std::to_string (at.line ()));
}

static void
_saved ()
{
  const auto old = decode_edit (
      cases::read_bytes (std::filesystem::path (DT_FIXTURES) / "v1.edit"));
  const overlay_settings expected{ { revision_id{ 13 }, instance_id{ 27 } },
                                   overlay_source::stage,
                                   100,
                                   0,
                                   100,
                                   overlay_scale::image,
                                   image_axis::longer,
                                   marker_axis::width,
                                   0,
                                   0,
                                   0 };
  _check (old->stack.at (0).params.as<overlay_settings> () == expected);
  _check (*decode_edit (encode_edit (old)) == *old);
  _check (defaults ("overlay") == overlay_settings{});
  _check (!valid_operation (overlay_settings{ .opacity = -1 })
          && !valid_operation (overlay_settings{ .scale = 0 })
          && !valid_operation (overlay_settings{ .alignment = 9 })
          && !valid_operation (overlay_settings{ .xoffset = 1.01f }));
  for (const auto mode :
       { overlay_scale::image, overlay_scale::height, overlay_scale::shorter,
         overlay_scale::longer, overlay_scale::advanced })
    for (const auto axis : { image_axis::width, image_axis::height,
                             image_axis::longer, image_axis::shorter })
      for (const auto marker : { marker_axis::width, marker_axis::height })
        {
          edit image{};
          const overlay_settings changed{ { revision_id{ 2 } },
                                          overlay_source::image,
                                          43,
                                          -117,
                                          39,
                                          mode,
                                          axis,
                                          marker,
                                          8,
                                          -.1f,
                                          .4f };
          image.stack = { { instance_id{ 3 }, changed } };
          _check (*decode_edit (encode_edit (cases::valid (image))) == image);
        }
}

static image_buffer
_solid (pixel_rect r, std::array<float, 4> values)
{
  auto result
      = image_buffer::allocate (r, { color_model::rgb, channel_role::alpha });
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < 4; ++c)
        result (x, y, c) = values[c];
  return result;
}

static void
_place (backend device)
{
  constexpr pixel_rect canvas{ -4, 7, 24, 16 };
  const auto base = _solid (canvas, { 2, 2, 2, .875f });
  auto marker = _solid ({ 3, -7, 12, 8 }, { 1, 0, 0, .5f });
  const auto photo = cases::rgb_original ({}, base);
  const auto render
      = [&] (const overlay_settings &p, pixel_rect area = { -4, 7, 24, 16 })
    {
      const auto input = base.crop (area);
      auto context = cases::context_of (input, canvas);
      context.frame.facts = &photo.facts;
      context.layer = &marker;
      context.frame.layer_bounds = marker.bounds ();
      const auto result
          = run_operation (input, present (bind_operation (p)), context,
                           device, memory_budget (SIZE_MAX));
      _check (result.stats.target == device);
      return result.pixels;
    };
  overlay_settings p{ .opacity = 50, .scale = 50 };
  for (int a = 0; a < 9; ++a)
    {
      p.alignment = a;
      const auto out = render (p);
      for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 24; ++x)
          {
            const auto u = x - (a % 3) * 6, v = y - (a / 3) * 4;
            const bool covered = u >= 0 && u < 12 && v >= 0 && v < 8;
            _check (out (x - 4, y + 7, 0) == (covered ? 1.75f : 2.f));
            _check (out (x - 4, y + 7, 1) == (covered ? 1.5f : 2.f));
            _check (out (x - 4, y + 7, 2) == (covered ? 1.5f : 2.f));
            _check (out (x - 4, y + 7, 3) == .875f);
          }
    }
  p.alignment = 0;
  p.xoffset = .125f;
  p.yoffset = .25f;
  auto shifted = render (p);
  _check (shifted (-2, 11) == 2 && shifted (-1, 11) == 1.75f
          && shifted (-1, 10) == 2);
  p.xoffset = p.yoffset = 0;
  p.rotation = 90;
  marker (4, -5, 0) = 5;
  const auto turned = render (p);
  _check (std::abs (turned (2, 8) - 2.75f) < 1e-5f && turned (5, 9) == 2);
  p.rotation = -27;
  p.scale = 25;
  const auto full = render (p);
  const auto part = render (p, { -2, 9, 6, 4 });
  for (int y = 9; y < 13; ++y)
    for (int x = -2; x < 4; ++x)
      _check (std::abs (part (x, y) - full (x, y)) < 1e-5f);
  p.rotation = 0;
  p.scale = 1;
  _check (render (p) (-4, 7) == 2);
  marker = _solid ({ 3, -7, 8, 12 }, { -2, 0, 0, 1 });
  p.scale = 100;
  p.opacity = 100;
  const auto frame = cases::frame_of (canvas);
  const auto ratio
      = [&] { return p.placement (frame, marker.bounds ()).scale; };
  _check (ratio () == 16.f / 12);
  p.scale_base = overlay_scale::longer;
  _check (ratio () == 2);
  p.scale_base = overlay_scale::shorter;
  _check (ratio () == 16.f / 12);
  p.scale_base = overlay_scale::height;
  _check (ratio () == 16.f / 12 && render (p) (-4, 7) == -2);
  p.scale_base = overlay_scale::advanced;
  for (auto axis : { image_axis::width, image_axis::height, image_axis::longer,
                     image_axis::shorter })
    {
      p.scale_img = axis;
      const float side
          = axis == image_axis::width || axis == image_axis::longer ? 24 : 16;
      p.scale_svg = marker_axis::width;
      _check (ratio () == side / 8);
      p.scale_svg = marker_axis::height;
      _check (ratio () == side / 12);
    }
}

static void
_nested ()
{
  constexpr pixel_rect canvas{ 0, 0, 12, 8 };
  constexpr revision_id pinned{ 1 };
  constexpr instance_id reader{ 42 }, producer{ 1 }, crop{ 2 }, bridge{ 3 };
  const pinned_source a (std::array<std::uint8_t, 1>{ 1 }),
      b (std::array<std::uint8_t, 1>{ 2 });
  const auto base = _solid (canvas, { 2, 2, 2, .875f }),
             red = _solid (canvas, { .5f, 0, 0, 1 });
  const auto original = cases::rgb_original (a.id (), base);
  edit main{}, layer{};
  main.source = a.id ();
  layer.source = b.id ();
  layer.stack = { { producer, exposure_settings{ 1 } },
                  { crop, crop_settings{ 0, 0, .5f, 1 } } };
  revision_resources available;
  available.originals.emplace (a.id (), a);
  available.originals.emplace (b.id (), b);
  const auto capture = [&]
    {
      available.revisions.insert_or_assign (pinned, cases::valid (layer));
      return capture_request (cases::valid (main), available, { canvas });
    };
  const auto run = [&] (const prepared_render &plan)
    {
      return evaluate (
                 plan, [&] (const prepared_stage &stage) -> render_input
                   { return { stage.key.revision ? red : base }; }, canvas)
          .pixels.pixels;
    };
  main.stack = { { reader, overlay_settings{} } };
  const auto empty = cases::plan (capture (), original);
  _check (empty.stages.size () == 1 && run (empty) (5, 5) == 2);
  main.stack[0].params = overlay_settings{ { pinned }, overlay_source::image };
  const auto filtered = capture ();
  auto plan = cases::plan (filtered, original);
  _check (plan.stages.size () == 2 && plan.stages[0].steps.size () == 1
          && plan.stages[0].frame.bounds.width == 6);
  const auto composed = run (plan);
  _check (composed (2, 3) == 2 && composed (3, 3) == .5f
          && composed (8, 3) == .5f && composed (9, 3) == 2);
  constexpr pixel_rect reduced{ 0, 0, 6, 4 };
  const auto scaled
      = capture_request (cases::valid (main), available,
                         { .region = reduced,
                           .grid = { .5 },
                           .purpose = render_purpose::export_file,
                           .resize_early = true });
  const auto half = cases::plan (scaled, original);
  const auto &nested = half.stages.front ().frame;
  const auto &reader_frame = half.stages.back ().steps.back ().frame;
  _check (nested.scale == 1
          && pixel_rect (nested.bounds) == pixel_rect{ 0, 0, 6, 8 }
          && reader_frame.layer_bounds == pixel_rect (nested.bounds)
          && reader_frame.scale == .5
          && pixel_rect (reader_frame.bounds) == reduced);
  const auto small
      = evaluate (
            half, [&] (const prepared_stage &stage) -> render_input
              { return { stage.key.revision ? red : base }; }, reduced)
            .pixels.pixels;
  _check (std::abs (small (2, 1) - .5f) < 1.e-6f
          && std::abs (small (5, 1) - 2.f) < 1.e-6f);
  layer.working = DT_COLORSPACE_LIN_REC709;
  const auto converted = run (cases::plan (capture (), original));
  // half a Rec.709 red in linear Rec.2020 (tests/unit/FRAME/frame.cc)
  _check (std::abs (converted (4, 3, 0) - .313702f) < 1e-5f
          && std::abs (converted (4, 3, 1) - .034548f) < 1e-5f
          && std::abs (converted (4, 3, 2) - .008196f) < 1e-5f);
  layer.working = default_working;
  // moving a disabled host step through the reader only changes the subrender
  main.stack.insert (main.stack.begin (),
                     { bridge, exposure_settings{}, false });
  const auto moved = capture ();
  _check (make_cache_key (*moved, original)
          != make_cache_key (*filtered, original));
  _check (run (cases::plan (moved, original)) (4, 3) == 1);
  main.stack.erase (main.stack.begin ());
  // a disabled producer still supplies the candidate for a retained mask
  layer.stack = { { producer, exposure_settings{ 1 } },
                  { bridge, overlay_settings{ { {}, producer } }, true,
                    mask_id{ 1 } } };
  layer.masks.emplace (
      mask_id{ 1 },
      mask{ producer, threshold{ guide::candidate, channel::red, .75f } });
  plan = cases::plan (capture (), original);
  const auto &masked = plan.stages[plan.stages.size () - 2].steps.front ();
  _check (!masked.apply && masked.candidate && masked.produce.size () == 1);
  _check (run (plan) (4, 3) == 1);
  layer.masks.clear ();
  layer.stack = { { producer, overlay_settings{ { pinned } } } };
  try
    {
      capture ();
      _check (false);
    }
  catch (const std::invalid_argument &)
    {
    }
  main.stack
      = { { producer, enlargecanvas_settings{ 50 } },
          { reader, overlay_settings{ .source = overlay_source::current } } };
  const auto self = cases::plan (capture (), original);
  _check (self.stages.size () == 2 && self.stages[0].steps.empty ()
          && self.stages.back ().frame.bounds.width == 18);
}

int
main (int argc, char **argv)
{
  _saved ();
  _place (argc == 1                                ? backend::cpu
          : std::string_view (argv[1]) == "opencl" ? backend::opencl
                                                   : backend::vulkan);
  _nested ();
}
