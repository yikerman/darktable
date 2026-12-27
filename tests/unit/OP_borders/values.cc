/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/borders/settings.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/OP_crop/labels.h"

using namespace dt;
using cases::check;
using ops::border_basis, ops::border_orientation, ops::borders_settings;

static void
_dimensions ()
{
  constexpr pixel_rect portrait{ -13, 6, 40, 60 };
  const auto initial = defaults ("borders");
  check (initial.get ("size") == .1f && initial.get ("aspect") == -1.f);
  const auto p = initial.as<borders_settings> ();
  check (p.layout (portrait).canvas == pixel_rect{ 0, 0, 47, 67 });
  const auto bound = present (bind_operation (initial));
  const auto change = bound.geometry (cases::frame_of (portrait));
  check (change.forward ({ -13, 6 }) == point_in<space::output>{ 4, 4 });
  check (change.reverse ({ 4, 4 }) == point_in<space::input>{ -13, 6 });

  // one quarter of the finished basis adds a third of its input extent
  for (const auto &[basis, padding] :
       { std::pair{ border_basis::automatic, 20 },
         { border_basis::width, 13 },
         { border_basis::height, 20 },
         { border_basis::shorter, 13 },
         { border_basis::longer, 20 } })
    check (borders_settings{ .basis = basis, .size = .25f }
               .layout (portrait)
               .canvas
           == pixel_rect{ 0, 0, 40 + padding, 60 + padding });

  check (borders_settings{ .size = .25f, .aspect = 0 }.layout (portrait).canvas
         == pixel_rect{ 0, 0, 49, 73 });
  check (borders_settings{ .size = .25f, .aspect = 2 }.layout (portrait).canvas
         == pixel_rect{ 0, 0, 53, 106 });
  check (borders_settings{ .size = .25f,
                           .aspect = 2,
                           .orientation = border_orientation::landscape }
             .layout (portrait)
             .canvas
         == pixel_rect{ 0, 0, 146, 73 });
  check (borders_settings{ .size = .25f,
                           .aspect = 2,
                           .orientation = border_orientation::landscape }
             .layout ({ 0, 0, 20, 30 }, .5)
             .canvas
         == pixel_rect{ 0, 0, 73, 37 });
  check (borders_settings{ .size = 0,
                           .aspect = 3,
                           .orientation = border_orientation::landscape }
             .layout ({ 0, 0, 1, 90 })
             .canvas
         == pixel_rect{ 0, 0, 270, 90 });
  check (p.layout ({ 0, 0, 1, 1 }).canvas == pixel_rect{ 0, 0, 1, 1 });

  const auto &spec = operation ("borders");
  check (spec.version () == 1 && spec.presets.size () == 2);
  const auto white
      = preset ("borders", spec.presets[0]).as<borders_settings> ();
  const auto black
      = preset ("borders", spec.presets[1]).as<borders_settings> ();
  check (white.aspect == 1.5f && white.color == std::array{ 1.f, 1.f, 1.f }
         && black.aspect == 1.5f && black.color == std::array{ 0.f, 0.f, 0.f }
         && black.frame_color == std::array{ 1.f, 1.f, 1.f });
  check (
      !valid_operation (borders_settings{ .aspect = .7f })
      && !valid_operation (borders_settings{ .size = .6f })
      && !valid_operation (borders_settings{ .frame_color = { 0, NAN, 0 } }));
  auto broken = initial;
  broken.fields.at ("color") = std::vector{ .5f, .25f };
  check (!valid_operation (broken));
}

static constexpr borders_settings framing{ .size = 1.f / 3,
                                           .horizontal_offset = 1.f / 3,
                                           .vertical_offset = 5.f / 8,
                                           .frame_size = .2f,
                                           .frame_offset = .5f,
                                           .color = { .2f, .3f, .4f },
                                           .frame_color = { .7f, .1f, .5f } };

static void
_render (backend device)
{
  // a 40x60 portrait gains 30 samples per axis, with margins (10, 19, 20, 11)
  // the 2 px ring starts 4 px from the image, then a 20x20 crop crosses it
  const cases::labels photo (40, 60);
  constexpr instance_id first{ 1 }, mat{ 2 }, trim{ 3 };
  constexpr mask_id mask{ 1 };
  crop_settings cut;
  cut.set_area ({ 0, 0, 70, 90 }, { 3, 12, 20, 20 });
  auto image = photo.photo (
      { { first, exposure_settings{} }, { mat, framing }, { trim, cut } });
  image.masks
      = { { mask, { first, threshold{ guide::input, channel::red, 0.f } } } };
  check (*decode_edit (encode_edit (cases::valid (image))) == image);
  render_options options{};
  options.plane = mask;
  const auto reference = photo.render (image, options);
  const auto &out = reference.pixels;
  check (out.bounds () == pixel_rect{ 0, 0, 20, 20 });
  for (int y = 0; y < 20; ++y)
    for (int x = 0; x < 20; ++x)
      {
        const int u = x + 3, v = y + 12;
        const bool source = u >= 10 && v >= 19;
        const bool ring = u >= 4 && v >= 13 && (u < 6 || v < 15);
        const float label = cases::label (u - 10, v - 19);
        constexpr std::array border{ .2f, .3f, .4f }, line{ .7f, .1f, .5f };
        for (int c = 0; c < 3; ++c)
          check (out (x, y, c)
                 == (source ? label * float (c + 1)
                     : ring ? line[c]
                            : border[c]));
        check (out (x, y, 3) == (source ? .5f : 1.f));
        check ((*reference.plane) (x, y) == (source ? 1.f : 0.f));
      }

  tile_stats stats;
  const auto tiled = evaluate_tiled (photo.request (image, options),
                                     photo.image, memory_budget (64 << 20),
                                     { 4, 3, false, &stats, device });
  check (cases::same (out, tiled.pixels, 0)
         && cases::same (*reference.plane, *tiled.plane, 0));
  check (!stats.retry_code
         && (device == backend::cpu || stats.device_tiles == stats.tiles));
}

static void
_sampled_ring (backend device)
{
  struct fixture
  {
    double scale;
    pixel_rect source, canvas, inner, outer;
  };
  // the native layout adds 30 samples per side pair. at half scale the 15
  // samples split 5/10 horizontally and 9/6 vertically, leaving a one-pixel
  // ring with a two-pixel gap. the projected landmark bounds the same pixels
  for (const auto &f : { fixture{ 1,
                                  { 10, 19, 40, 60 },
                                  { 0, 0, 70, 90 },
                                  { 6, 15, 48, 68 },
                                  { 4, 13, 52, 72 } },
                         { .5,
                           { 5, 9, 20, 30 },
                           { 0, 0, 35, 45 },
                           { 3, 7, 24, 34 },
                           { 2, 6, 26, 36 } } })
    {
      const cases::labels photo (f.source.width, f.source.height, f.scale);
      const auto &input = photo.image.rgb ();
      const auto op = present (bind_operation (operation_values (framing)));
      auto context = cases::context_of (input);
      const auto change = op.geometry (context.frame);
      check (change.bounds == tag<space::output> (f.canvas));
      constexpr point_in<space::input> landmark{ 7, 8 };
      const auto placed = change.forward (landmark);
      check (placed
                 == point_in<space::output>{ f.source.x + 7., f.source.y + 8. }
             && change.reverse (placed) == landmark);
      context.window = change.bounds;
      const auto result = run_operation (input, op, context, device,
                                         memory_budget (2 << 20));
      const auto contains_sample = [] (pixel_rect r, int x, int y)
        {
          return x >= r.x && x < r.x + r.width && y >= r.y
                 && y < r.y + r.height;
        };
      for (int y = 0; y < f.canvas.height; ++y)
        for (int x = 0; x < f.canvas.width; ++x)
          {
            const bool source = contains_sample (f.source, x, y);
            const bool line = contains_sample (f.outer, x, y)
                              && !contains_sample (f.inner, x, y);
            const auto value
                = source ? cases::label (x - f.source.x, y - f.source.y)
                  : line ? .7f
                         : .2f;
            check (result.pixels (x, y) == value);
          }
      check (result.pixels (int (placed.x), int (placed.y))
             == cases::label (7, 8));
    }
}

static void
_flush (backend device)
{
  const cases::labels photo (40, 60);
  const auto &input = photo.image.rgb ();
  auto context = cases::context_of (input);
  auto p = borders_settings{ .frame_size = 1, .frame_offset = 1 };
  const auto run = [&]
    {
      const auto op = present (bind_operation (operation_values (p)));
      context.window = op.geometry (context.frame).bounds;
      return run_operation (input, op, context, device,
                            memory_budget (1 << 20))
          .pixels;
    };
  // seven added samples split four and three; the line reaches the far edges
  const auto flush = run ();
  check (flush.bounds () == pixel_rect{ 0, 0, 47, 67 });
  check (flush (0, 10) == 1.f && flush (1, 10) == 0.f
         && flush (46, 10) == 0.f);
  check (flush (10, 0) == 1.f && flush (10, 1) == 0.f
         && flush (10, 66) == 0.f);
  p.horizontal_offset = 1;
  const auto one_side = run ();
  check (one_side (0, 10) == 1.f && one_side (6, 10) == 1.f
         && one_side (46, 10) == cases::label (39, 6));
  p.size = 0;
  check (cases::same (run (), input, 0));
}

static void
_offset (backend device)
{
  // nonzero origin and non-unit scale, with a border-only tile and a window
  // crossing the photograph
  const pixel_rect source{ 17, -6, 40, 60 };
  auto input = image_buffer::allocate (
      source, { color_model::rgb, channel_role::alpha }, { .5 });
  for (int y = -6; y < 54; ++y)
    for (int x = 17; x < 57; ++x)
      {
        input (x, y, 0) = float (-x);
        input (x, y, 1) = float (y);
        input (x, y, 2) = 5.f;
        input (x, y, 3) = .125f;
      }
  const auto bound = present (bind_operation (operation_values (framing)));
  auto context = cases::context_of (input);
  const auto picture = bound.geometry (context.frame).forward ({ 17, -6 });
  for (const auto window : { output_area{ 0, 0, 1, 1 },
                             { int (picture.x) - 1, int (picture.y), 3, 2 } })
    {
      context.window = window;
      const auto need = bound.needs (context.frame, window);
      auto out = run_operation (input.crop (need), bound, context, device,
                                memory_budget (1 << 20));
      check (out.pixels.bounds () == pixel_rect (window)
             && out.pixels.grid ().scale == .5);
      check (out.pixels (window.x, window.y) == .2f
             && out.pixels (window.x, window.y, 3) == 1.f);
      if (window.width == 3)
        check (out.pixels (window.x + 1, window.y) == -17.f
               && out.pixels (window.x + 1, window.y, 3) == .125f);
    }
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _dimensions ();
  _render (device);
  _sampled_ring (device);
  _flush (device);
  _offset (device);
}
