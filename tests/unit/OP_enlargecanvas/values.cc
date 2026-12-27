/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/enlargecanvas/settings.h"
#include "ops/flip/settings.h"
#include "tests/unit/OP_crop/labels.h"

using namespace dt;
using cases::check;
using ops::canvas_color, ops::enlargecanvas_settings;

static void
_pixels (backend device, const enlargecanvas_settings &p, pixel_rect source,
         double scale, output_area canvas, int left, int top,
         const std::array<float, 3> &color)
{
  auto input = image_buffer::allocate (
      source, { color_model::rgb, channel_role::alpha }, { scale });
  auto coverage = image_buffer::allocate (
      source, { color_model::none, channel_role::coverage }, input.grid ());
  for (int y = 0; y < source.height; ++y)
    for (int x = 0; x < source.width; ++x)
      {
        const int u = x + source.x, v = y + source.y;
        input (u, v, 0) = -cases::label (x, y);
        input (u, v, 1) = cases::label (x, y);
        input (u, v, 2) = 2;
        input (u, v, 3) = .125f;
        coverage (u, v) = cases::label (x, y) / 4096.f;
      }
  const auto op = present (bind_operation (operation_values (p)));
  auto context = cases::context_of (input);
  const auto frame = op.geometry (context.frame);
  const point_in<space::input> marker{ source.x + 3., source.y + 4. };
  const point_in<space::output> placed{ left + 3., top + 4. };
  check (frame.bounds == canvas && frame.forward (marker) == placed
         && frame.reverse (placed) == marker);
  for (const auto window :
       { canvas, output_area{ 0, 0, 1, 1 }, output_area{ left - 1, top, 3, 2 },
         output_area{ canvas.width - 2, canvas.height - 2, 2, 2 } })
    {
      context.window = window;
      const auto needs = op.needs (context.frame, window);
      const auto run = [&] (const image_buffer &buffer)
        {
          auto result = run_operation (buffer.crop (needs), op, context,
                                       device, memory_budget (1 << 20));
          check (!result.stats.retry_code && result.pixels.bounds () == window
                 && result.pixels.format () == buffer.format ()
                 && result.pixels.grid () == input.grid ());
          return result.pixels;
        };
      const auto out = run (input), mask = run (coverage);
      for (int y = window.y; y < window.y + window.height; ++y)
        for (int x = window.x; x < window.x + window.width; ++x)
          {
            const int u = x - left, v = y - top;
            const bool inside
                = u >= 0 && u < source.width && v >= 0 && v < source.height;
            const auto label = cases::label (u, v);
            check (out (x, y, 0) == (inside ? -label : color[0])
                   && out (x, y, 1) == (inside ? label : color[1])
                   && out (x, y, 2) == (inside ? 2.f : color[2])
                   && out (x, y, 3) == (inside ? .125f : 1.f)
                   && mask (x, y) == (inside ? label / 4096.f : 0.f));
          }
    }
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto &spec = operation ("enlargecanvas");
  check (spec.version () == 1 && spec.presets.empty () && spec.order == 16.5);
  const auto defaults_saved = defaults ("enlargecanvas");
  for (auto key :
       { "percent_left", "percent_right", "percent_top", "percent_bottom" })
    check (defaults_saved.get (key) == 0);
  check (defaults_saved.get<int> ("color") == 0);
  check (!valid_operation (enlargecanvas_settings{ .percent_left = -1 })
         && !valid_operation (enlargecanvas_settings{ .percent_right = 101 })
         && !valid_operation (enlargecanvas_settings{ .percent_top = NAN })
         && !valid_operation (
             enlargecanvas_settings{ .color = canvas_color (5) }));
  const auto unchanged = defaults_saved.as<enlargecanvas_settings> ();
  check (unchanged.geometry (cases::frame_of ({ 0, 0, 40, 24 })).bounds
             == output_area{ 0, 0, 40, 24 }
         && unchanged.geometry (cases::frame_of ({ 0, 0, 3, 4 })).bounds
                == output_area{ 0, 0, 5, 5 });

  constexpr std::array colors{ std::array{ 0.f, 1.f, 0.f },
                               std::array{ 1.f, 0.f, 0.f },
                               std::array{ 0.f, 0.f, 1.f },
                               std::array{ 0.f, 0.f, 0.f },
                               std::array{ 1.f, 1.f, 1.f } };
  for (int color = 0; color < int (colors.size ()); ++color)
    _pixels (device,
             { .percent_left = 25,
               .percent_bottom = 50,
               .color = canvas_color (color) },
             { 0, 0, 40, 24 }, 1, { 0, 0, 50, 36 }, 10, 0, colors[color]);

  // native padding 5+13 columns and 5+2 rows. raster placement rounds 7*21/31
  // up to five. the old point transform truncated it to four
  const enlargecanvas_settings asymmetric{ 13, 33, 21, 10,
                                           canvas_color::blue };
  _pixels (device, asymmetric, { 17, -6, 40, 24 }, 1, { 0, 0, 58, 31 }, 5, 5,
           colors[2]);
  _pixels (device, asymmetric, { -17, 6, 20, 12 }, .5, { 0, 0, 29, 16 }, 3, 3,
           colors[2]);

  const cases::labels photo (40, 24);
  const instance_id source{ 1 }, canvas{ 2 };
  const mask_id bright{ 1 };
  auto image = photo.photo (
      { { source, defaults ("flip") }, { canvas, asymmetric } });
  image.masks
      = { { bright,
            { source, threshold{ guide::input, channel::red, 1000 } } } };
  check (*decode_edit (encode_edit (cases::valid (image))) == image);
  render_options options{};
  options.plane = bright;
  const auto request = photo.request (image, options);
  const auto whole = evaluate_photo (request, photo.image);
  check (whole.pixels.bounds () == pixel_rect{ 0, 0, 58, 31 });
  check ((*whole.plane) (5, 15) == 1.f && (*whole.plane) (4, 15) == 0.f
         && (*whole.plane) (5, 14) == 0.f && (*whole.plane) (5, 29) == 0.f);
  tile_stats stats;
  const auto tiles
      = evaluate_tiled (request, photo.image, memory_budget (8 << 20),
                        { 4, 3, false, &stats, device });
  check (cases::same (tiles.pixels, whole.pixels, 0)
         && cases::same (*tiles.plane, *whole.plane, 0) && !stats.retry_code
         && (device == backend::cpu || stats.tiles == stats.device_tiles));
}
