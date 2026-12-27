/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/operation_definition.hpp"
#include "kernels/copy_window.h"
#include "kernels/reorient.h"
#include "ops/blurs/settings.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "runtime/operation.h"
#include "tests/unit/OP_crop/labels.h"

// two operations with other kinds of geometry than crop. they use only what
// any operation declares: one grows the frame, the other exchanges its axes
namespace dt::ops
{
struct margins_settings
{
  static constexpr auto name = "margins";
  std::int32_t left = 3, bottom = 2;
};
struct quarter_turn_settings
{
  static constexpr auto name = "quarter_turn";
};

static frame_change
_shift (const margins_settings &m, const operation_frame &input)
{
  const auto in = input.bounds;
  return { .bounds = { 0, 0, in.width + m.left, in.height + m.bottom },
           .forward
           = [in, m] (point_in<space::input> p) -> point_in<space::output>
             { return { p.x - in.x + m.left, p.y - in.y }; },
           .reverse
           = [in, m] (point_in<space::output> p) -> point_in<space::input>
             { return { p.x + in.x - m.left, p.y + in.y }; } };
}

static frame_change
_turn (const quarter_turn_settings &, const operation_frame &input)
{
  const auto in = input.bounds;
  return { .bounds = { 0, 0, in.height, in.width },
           .forward
           = [in] (point_in<space::input> p) -> point_in<space::output>
             { return { in.height - 1 - (p.y - in.y), p.x - in.x }; },
           .reverse
           = [in] (point_in<space::output> p) -> point_in<space::input>
             { return { in.x + p.y, in.y + in.height - 1 - p.x }; } };
}

template <class S,
          frame_change (*Geometry) (const S &, const operation_frame &)>
static input_area
_needs (const S &settings, const operation_frame &input, output_area window)
{
  return source_area (Geometry (settings, input), input.bounds, window);
}

using s = margins_settings;
extern const operation_spec margins_spec = operation_definition<s>{
  .label = "margins",
  .model = color_model::rgb,
  .fields = { { "left", &s::left, "left", 0, 100 },
              { "bottom", &s::bottom, "bottom", 0, 100 } },
  .needs = _needs<s, _shift>,
  .geometry = _shift,
  .order = 1
};

// the margin is transparent black
image_buffer
margins (device_chain &chain, const image_buffer &input,
         const margins_settings &m, const operation_context &context)
{
  auto out = chain.allocate (context.window, input.format (),
                             { context.frame.scale });
  chain.submit (kernels::copy_window, input, context.frame.bounds.x - m.left,
                context.frame.bounds.y, out);
  return out;
}

extern const operation_spec quarter_turn_spec
    = operation_definition<quarter_turn_settings>{
        .label = "quarter turn",
        .model = color_model::rgb,
        .needs = _needs<quarter_turn_settings, _turn>,
        .geometry = _turn,
        .order = 2
      };

image_buffer
quarter_turn (device_chain &chain, const image_buffer &input,
              const quarter_turn_settings &p, const operation_context &context)
{
  // offsets rather than input.crop(), whose host samples a device chain never
  // sees
  const auto source = _needs<quarter_turn_settings, _turn> (p, context.frame,
                                                            context.window);
  const int x = source.x - input.bounds ().x,
            y = source.y + source.height - 1 - input.bounds ().y;
  auto out = chain.allocate (context.window, input.format (),
                             { context.frame.scale });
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
    if (spec->reframes ())
      cases::check_geometry (defaults (spec->name), photo);

  // 13x9 becomes 9x13, then 12x15 with the picture from column 3, then rows 1
  // to 15 and columns 1 to 11 of that
  const instance_id first{ 1 }, turn{ 2 }, canvas{ 3 }, trim{ 4 }, last{ 5 };
  const mask_id bright{ 6 };
  crop_settings edges;
  edges.set_area ({ 0, 0, 12, 15 }, { 1, 1, 10, 14 });
  auto image
      = photo.photo ({ { first, exposure_settings{ 0 } },
                       { turn, defaults ("quarter_turn") },
                       { canvas, defaults ("margins") },
                       { trim, edges },
                       { last, exposure_settings{ 1 }, true, bright } });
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
  soft.stack.push_back (
      { instance_id{ 7 }, blurs_settings{ .legacy_radius = 2 } });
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
      const auto p
          = points.forward (point_in<space::input>{ double (x), double (y) });
      const auto q = points.reverse (p);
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
