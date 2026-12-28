/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/variables.h"
#include "ir/edit_codec.h"
#include "ops/borders/settings.h"
#include "ops/dither/settings.h"
#include "ops/exposure/settings.h"
#include "ops/watermark/settings.h"
#include "runtime/delivery.h"
#include "runtime/dispatch.h"
#include "session/edit_session.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/render.h"

#include <bit>
#include <cmath>

using namespace dt;
using namespace dt::ops;
using cases::check, cases::close;

namespace
{
constexpr instance_id mark{ 1 }, frame{ 2 }, effect{ 3 };
constexpr auto solid
    = R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="8" height="4">
<rect width="8" height="4" fill="$(WATERMARK_COLOR)"/></svg>)svg";

pinned_asset
_svg (std::string_view input)
{
  return pinned_asset (
      { std::bit_cast<const std::uint8_t *> (input.data ()), input.size () });
}

image_buffer
_base (pixel_rect canvas, double scale = 1)
{
  auto out = image_buffer::allocate (
      canvas, { color_model::rgb, channel_role::alpha }, { scale });
  for (int y = canvas.y; y < canvas.y + canvas.height; ++y)
    for (int x = canvas.x; x < canvas.x + canvas.width; ++x)
      for (int c = 0; c < 4; ++c)
        out (x, y, c) = c == 3 ? .375f : .25f;
  return out;
}

void
_saved ()
{
  const auto &spec = operation ("watermark");
  check (spec.version () == 1 && spec.output_effect && spec.uses_variables);
  check (defaults (spec.name).as<watermark_settings> ()
         == watermark_settings{});
  check (!valid_operation (watermark_settings{ .filename = "../sample.svg" })
         && !valid_operation (watermark_settings{ .opacity = 101 })
         && !valid_operation (watermark_settings{ .rotate = 181 })
         && !valid_operation (watermark_settings{ .scale = .5f })
         && !valid_operation (watermark_settings{ .alignment = 9 })
         && !valid_operation (watermark_settings{ .xoffset = -1.01f }));
  edit image{};
  image.stack = { { mark, watermark_settings{} } };
  edit_session history (cases::valid (image));
  const watermark_settings chosen{ .filename = "mark.svg",
                                   .text = "hello",
                                   .font = "Sans Bold 14",
                                   .artwork = _svg (solid).id (),
                                   .color = { .1f, .6f, .25f },
                                   .opacity = 42,
                                   .rotate = -70,
                                   .scale = 275,
                                   .scale_base = overlay_scale::advanced,
                                   .scale_img = image_axis::height,
                                   .scale_svg = marker_axis::height,
                                   .alignment = 2,
                                   .xoffset = .1f,
                                   .yoffset = -.2f };
  const auto next = checked (apply_preset (
      image, mark,
      { chosen,
        { "filename", "text", "font", "artwork", "color", "opacity", "rotate",
          "scale", "scale_base", "scale_img", "scale_svg", "alignment",
          "xoffset", "yoffset" } }));
  check (history.apply (next) == edit_result::changed);
  check (decode_edit (encode_edit (history.current ()))
             ->stack[0]
             .params.as<watermark_settings> ()
         == chosen);
  check (history.undo () && *history.current () == image);
  check (history.redo () && *history.current () == *next);
  auto replacement = next->stack.front ().params;
  replacement.patch ({ { "filename", std::string ("simple-text.svg") } });
  check (!replacement.as<watermark_settings> ().artwork);
}

image_buffer
_render (const image_buffer &input, watermark_settings p,
         const pinned_asset &graphic, backend device)
{
  const std::map assets{ std::pair{ graphic.id (), graphic } };
  p.artwork = graphic.id ();
  auto context = cases::context_of (input);
  context.assets = &assets;
  auto op = present (bind_operation (p));
  op.settings = resolver_for ("watermark") ({}, op.settings, context);
  auto out
      = run_operation (input, op, context, device, memory_budget (1 << 20));
  check (out.stats.target == device);
  return out.pixels;
}

void
_coverage (backend device)
{
  auto input = _base ({ -3, 5, 3, 1 }, .25);
  const auto graphic
      = _svg (R"(<svg xmlns="http://www.w3.org/2000/svg" width="3" height="1">
<rect x="1" width="1" height="1" fill="red" opacity=".5"/>
<rect x="2" width="1" height="1" fill="blue"/></svg>)");
  for (int x = -3; x < 0; ++x)
    {
      input (x, 5, 0) = 2;
      input (x, 5, 1) = -.5;
    }
  const auto out = _render (input, { .opacity = 50 }, graphic, device);
  for (int x = -3; x < 0; ++x)
    {
      const auto a = x == -3 ? 0. : x == -2 ? 64. / 255 : .5;
      close (out (x, 5, 0), std::lerp (2., double (x == -2), a), 1e-6);
      close (out (x, 5, 1), -.5 * (1 - a), 1e-6);
      close (out (x, 5, 2), std::lerp (.25, double (x == -1), a), 1e-6);
      check (out (x, 5, 3) == .375f);
    }
  for (const auto &unchanged :
       { _render (input, {}, _svg ("bad"), device),
         _render (input, { .opacity = 0 }, graphic, device),
         _render (input, { .filename = "bad.pdf" }, graphic, device) })
    check (unchanged.raw () == input.raw ());
}

void
_placement (backend device)
{
  const auto base = _base ({ -7, 4, 32, 16 });
  const auto context = cases::context_of (base);
  const auto initial = resolver_for ("watermark") (
      {}, typed_settings (watermark_settings{}), context);
  check (initial.as<watermark_settings> ().pixels != nullptr);
  const auto rect = _svg (solid);
  const auto placed = [&] (watermark_settings p, pixel_rect expected)
    {
      for (int a = 0; a < 9; ++a)
        {
          p.alignment = a;
          const auto result = _render (base, p, rect, device);
          const int left = expected.x + (a % 3) * (32 - expected.width) / 2;
          const int top = expected.y + (a / 3) * (16 - expected.height) / 2;
          for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 32; ++x)
              {
                const bool inside = x >= left && x < left + expected.width
                                    && y >= top && y < top + expected.height;
                close (result (x - 7, y + 4), inside ? 0.f : .25f, 1e-6);
              }
        }
    };
  placed ({ .scale = 25 }, { 0, 0, 8, 4 });
  placed ({ .rotate = 90, .scale = 25 }, { 0, 0, 4, 8 });
  placed ({ .scale = 25,
            .scale_base = overlay_scale::height,
            .xoffset = .125f,
            .yoffset = -.125f },
          { 4, -2, 8, 4 });
  placed (
      { .scale = 25, .scale_base = overlay_scale::longer, .yoffset = .125f },
      { 0, 4, 8, 4 });
  placed (
      { .scale = 25, .scale_base = overlay_scale::shorter, .xoffset = .125f },
      { 2, 0, 4, 2 });
  for (auto axis : { image_axis::width, image_axis::longer, image_axis::height,
                     image_axis::shorter })
    for (auto marker : { marker_axis::width, marker_axis::height })
      {
        const int width
            = (axis == image_axis::width || axis == image_axis::longer ? 8 : 4)
              * (marker == marker_axis::width ? 1 : 2);
        placed ({ .scale = 25,
                  .scale_base = overlay_scale::advanced,
                  .scale_img = axis,
                  .scale_svg = marker },
                { 0, 0, width, width / 2 });
      }
}

void
_order (backend device)
{
  constexpr pixel_rect area{ 0, 0, 48, 24 };
  const pinned_source source{ std::array<std::uint8_t, 1>{ 42 } };
  const auto original = cases::rgb_original (source.id (), _base (area),
                                             DT_COLORSPACE_LIN_REC709);
  const auto art = _svg (solid);
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  resources.assets.emplace (art.id (), art);
  edit image{};
  image.source = source.id ();
  image.working = DT_COLORSPACE_LIN_REC709;
  watermark_settings p{ .artwork = art.id (), .opacity = 50 };
  image.stack = { { mark, p }, { effect, exposure_settings{}, false } };
  render_options options{ .region = area,
                          .purpose = render_purpose::export_file };
  auto capture = [&]
    { return capture_request (cases::valid (image), resources, options); };
  const auto codes = [&]
    {
      const auto request = capture ();
      return std::get<image_buffer> (
          deliver_pixels (*request, evaluate_photo (request, original))
              .pixels);
    };
  // half black over .25 gray is half of the encoded value in delivery,
  // but an ordinary active edit after the marker encodes .125 instead
  check (output_start (image, options) == 0);
  close (codes () (0, 0), .53709873 / 2, 1e-6);
  image.stack.back ().enabled = true;
  check (output_start (image, options) == 2);
  close (codes () (0, 0), 1.055 * std::pow (.125, 1. / 2.4) - .055, 1e-6);
  p.color = { 1, 0, 0 };
  p.scale = 25;
  p.alignment = 0;
  image.stack = { { mark, p } };
  image = *checked (insert_default (
      image, { frame, borders_settings{ .size = .25f,
                                        .color = { .25f, .25f, .25f } } }));
  image = *checked (insert_default (
      image, { effect, dither_settings{ dither_method::posterize2 } }));
  check (image.stack[0].id == effect && image.stack[1].id == frame
         && image.stack[2].id == mark);
  options.grid.scale = .5;
  options.region = { 0, 0, 32, 20 };
  check (photo_bounds (image, original, options) == options.region);
  const auto request = capture ();
  tile_stats stats;
  const auto result
      = evaluate_tiled (request, original, memory_budget (1 << 22),
                        { 5, 3, false, &stats, device });
  check (result.output && stats.tiles > 1 && !stats.retry_code);
  const auto &out = result.pixels;
  for (int y = 0; y < 20; ++y)
    for (int x = 0; x < 32; ++x)
      {
        const bool inside = x >= 4 && x < 28 && y >= 4 && y < 16;
        const bool marked = x < 8 && y < 4;
        close (out (x, y, 0), inside ? 1 : marked ? .625 : .25, 1e-6);
        close (out (x, y, 1), inside ? 1 : marked ? .125 : .25, 1e-6);
      }

  const auto title = _svg (
      R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="48" height="24"><rect width="48" height="24" fill="$(TITLE)"/></svg>)svg");
  resources.assets.emplace (title.id (), title);
  image.stack = { { mark, watermark_settings{ .artwork = title.id () } } };
  options = { .region = area };
  output_variables variables;
  variables.metadata["title"] = "red";
  options.variables = std::make_shared<const output_variables> (variables);
  const auto red = capture ();
  variables.metadata["title"] = "blue";
  options.variables = std::make_shared<const output_variables> (variables);
  const auto blue = capture ();
  check (
      !(make_cache_key (*red, original) == make_cache_key (*blue, original)));
  render_dispatch engine;
  close (engine.render (red, original).pixels (0, 0), 1, 1e-6);
  close (engine.render (blue, original).pixels (0, 0), 0, 1e-6);
  check (uses_variables (image));
  image.stack.front ().enabled = false;
  check (!uses_variables (image));
  check (uses_variables (
      image, channel_view{ mark, guide::candidate, mask_channel::gray }));
  image.masks.emplace (
      mask_id{ 1 },
      mask{ mark, threshold{ guide::candidate, channel::red, .5f } });
  check (uses_variables (image));
  image.masks.clear ();
  const auto bypass = capture ();
  options.variables.reset ();
  check (make_cache_key (*bypass, original)
         == make_cache_key (*capture (), original));
}
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _saved ();
  _coverage (device);
  _placement (device);
  _order (device);
}
