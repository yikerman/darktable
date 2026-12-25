/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/copy_window.h"
#include "kernels/reorient.h"
#include "ops/crop/settings.h"
#include "runtime/operation.h"
#include "tests/unit/OP_crop/labels.h"

// two operations with other kinds of geometry than crop. they use only what
// any operation declares: one grows the frame, the other exchanges its axes
namespace dt::ops
{
static int
_margin (const operation_values &v, const char *side)
{
  return v.get<std::int32_t> (side);
}

extern const operation_spec margins_spec{
  .name = "margins",
  .label = "margins",
  .model = color_model::rgb,
  .fields
  = { { "left", "left", 3, 0, 100 }, { "bottom", "bottom", 2, 0, 100 } },
  .blend = false,
  .geometry = operation_geometry{
      [] (const operation_values &v, pixel_rect in)
        {
          return pixel_rect{ 0, 0, in.width + _margin (v, "left"),
                             in.height + _margin (v, "bottom") };
        },
      [] (const operation_values &v, pixel_rect in, pixel_point p)
        {
          return pixel_point{ p.x - in.x + _margin (v, "left"), p.y - in.y };
        },
      [] (const operation_values &v, pixel_rect in, pixel_point p)
        {
          return pixel_point{ p.x + in.x - _margin (v, "left"), p.y + in.y };
        } }
};

// the margin is transparent black
image_buffer
margins (device_chain &chain, const image_buffer &input,
         const operation_context &context)
{
  auto out = chain.allocate (*context.output, input.format (),
                             { input.grid ().scale });
  chain.submit (kernels::copy_window, input,
                context.domain.x - _margin (context.params, "left"),
                context.domain.y, out);
  return out;
}

extern const operation_spec quarter_turn_spec{
  .name = "quarter_turn",
  .label = "quarter turn",
  .model = color_model::rgb,
  .blend = false,
  .geometry = operation_geometry{
      [] (const operation_values &, pixel_rect in)
        { return pixel_rect{ 0, 0, in.height, in.width }; },
      [] (const operation_values &, pixel_rect in, pixel_point p)
        { return pixel_point{ in.height - 1 - (p.y - in.y), p.x - in.x }; },
      [] (const operation_values &, pixel_rect in, pixel_point p)
        { return pixel_point{ in.x + p.y, in.y + in.height - 1 - p.x }; } }
};

image_buffer
quarter_turn (device_chain &chain, const image_buffer &input,
              const operation_context &context)
{
  // offsets rather than input.crop(), whose host samples a device chain never
  // sees
  const auto source
      = required_input (context.params, context.domain, *context.output);
  const int x = source.x - input.bounds ().x,
            y = source.y + source.height - 1 - input.bounds ().y;
  auto out = chain.allocate (*context.output, input.format (),
                             { input.grid ().scale });
  chain.submit (kernels::reorient, input, 1, x, y, 1, -1, out);
  return out;
}
}

using namespace dt;
using cases::check, cases::label;

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const cases::labels photo (13, 9);
  for (const auto *spec : operations ())
    cases::check_geometry (defaults (spec->name), photo);

  // 13x9 becomes 9x13, then 12x15 with the picture from column 3, then rows 1
  // to 15 and columns 1 to 11 of that
  const instance_id first{ 1 }, turn{ 2 }, canvas{ 3 }, trim{ 4 }, last{ 5 };
  const mask_id bright{ 6 };
  crop_settings edges;
  edges.set_area ({ 0, 0, 12, 15 }, { 1, 1, 10, 14 });
  auto image = photo.photo ({ { first, exposure{ 0 } },
                              { turn, defaults ("quarter_turn") },
                              { canvas, defaults ("margins") },
                              { trim, edges.values () },
                              { last, exposure{ 1 }, true, bright } });
  image.masks
      = { { bright,
            { first, threshold{ guide::input, channel::red, 500 } } } };
  render_options options{};
  options.plane = bright;
  const auto expected = [&] (int x, int y)
    {
      const int u = x + 1 - 3, v = y + 1;
      return u >= 0 && u < 9 && v < 13 ? label (v, 8 - u) : 0;
    };
  const auto cold = photo.render (image, options);
  check (cold.pixels.bounds () == pixel_rect{ 0, 0, 10, 14 });
  for (int y = 0; y < 14; ++y)
    for (int x = 0; x < 10; ++x)
      {
        const auto value = expected (x, y);
        check (cold.pixels (x, y) == (value >= 500 ? 2 * value : value)
               && (*cold.plane) (x, y) == float (value >= 500));
      }

  // the smallest tiles include some that see nothing but the margin
  for (const auto &[width, height] : { std::pair{ 1, 1 }, { 4, 3 } })
    {
      const auto tiled
          = evaluate_tiled (photo.request (image, options), photo.image,
                            memory_budget (8 << 20), { width, height });
      check (cases::same (cold.pixels, tiled.pixels)
             && cases::same (*cold.plane, *tiled.plane));
    }
  // samples around an edge of the picture are needed across all three frames
  auto soft = image;
  soft.stack.push_back ({ instance_id{ 7 }, blur{ 2 } });
  soft.masks.at (bright).refine = { guide::input, 3 };
  check (cases::same (photo.render (soft).pixels,
                      evaluate_tiled (photo.request (soft), photo.image,
                                      memory_budget (8 << 20), { 4, 3 })
                          .pixels));
  tile_stats stats;
  const auto resident = evaluate_tiled (photo.request (image), photo.image,
                                        memory_budget (64 << 20),
                                        { 4, 3, false, &stats, device });
  check (cases::same (cold.pixels, resident.pixels) && !stats.retry_code
         && (device == backend::cpu || stats.device_tiles == stats.tiles));

  // points follow the photograph from the input of the first change to the
  // screen
  const edit_projection points (image, turn, photo_frame (photo.image));
  for (const auto &[x, y] : { std::pair{ 0, 0 }, { 12, 0 }, { 5, 7 } })
    {
      const auto p = points.forward (pixel_point{ double (x), double (y) }),
                 q = points.reverse (p);
      check (expected (int (p.x), int (p.y)) == label (x, y) && q.x == x
             && q.y == y);
    }

  // a tool on the margins sees the turned picture without them and without the
  // later crop
  render_options tool{};
  unframe (tool, image, canvas);
  check (tool.unframed == std::set{ canvas, trim });
  const auto view = photo.render (image, tool).pixels;
  check (view.bounds () == pixel_rect{ 0, 0, 9, 13 }
         && view (0, 0) == 2 * label (0, 8) && view (8, 12) == label (12, 0));
}
