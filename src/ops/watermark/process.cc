/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/watermark.h"
#include "codecs/watermark_text.h"
#include "kernels/cairo_over.h"
#include "ops/watermark/settings.h"
#include "runtime/operation.h"

#include <bit>
#include <cmath>
#include <glib.h>
#include <numbers>

namespace dt::ops
{
std::span<const watermark_template>
watermarks ()
{
  static constexpr watermark_template all[]{
#include "watermarks.inc"
  };
  return all;
}

static std::optional<pinned_asset>
_source (const watermark_settings &p, const operation_context &context)
{
  if (p.artwork)
    return context.assets->at (*p.artwork);
  for (const auto &[name, svg] : watermarks ())
    if (name == p.filename)
      return pinned_asset (
          { std::bit_cast<const std::uint8_t *> (svg.data ()), svg.size () });
  return {};
}

watermark_settings
watermark_resolve (const watermark_settings &p,
                   const operation_context &context)
{
  if (!p.opacity)
    return p;
  auto source = _source (p, context);
  if (!source)
    return p;
  const auto &frame = context.frame;
  const pixel_rect canvas = frame.bounds;
  try
    {
      const auto ext
          = std::filesystem::path (p.filename).extension ().string ();
      if (!g_ascii_strcasecmp (ext.c_str (), ".svg"))
        {
          auto variables = frame.render && frame.render->variables
                               ? *frame.render->variables
                               : output_variables{ .environment = {} };
          source = expand_watermark_svg (*source, p.text, p.font, p.color,
                                         std::move (variables));
        }
      else if (g_ascii_strcasecmp (ext.c_str (), ".png"))
        return p;
      const watermark_art art (*source, context.scratch);
      const auto marker = art.bounds ();
      const auto [ratio, xbase, ybase] = scale_marker (
          canvas, marker, p.scale_base, p.scale_img, p.scale_svg, p.scale);

      // align the rotated bounding box, then recover the rotated top left
      const float angle = -p.rotate * std::numbers::pi_v<float> / 180.f;
      const float c = std::cos (angle), s = std::sin (angle);
      const auto x = ratio * marker.width * .5f,
                 y = ratio * marker.height * .5f;
      const float half_w = std::abs (c * x) + std::abs (s * y);
      const float half_h = std::abs (s * x) + std::abs (c * y);
      const pixel_point origin{
        canvas.x + half_w + (p.alignment % 3) * (canvas.width * .5f - half_w)
            + p.xoffset * xbase - c * x + s * y,
        canvas.y + half_h + (p.alignment / 3) * (canvas.height * .5f - half_h)
            + p.yoffset * ybase - s * x - c * y
      };
      auto resolved = p;
      resolved.pixels
          = std::make_shared<const std::vector<std::uint32_t>> (art.rasterize (
              canvas, ratio, origin, angle, context.retain, context.scratch));
      return resolved;
    }
  catch (const std::invalid_argument &)
    {
      // unreadable artwork leaves the photograph unchanged
      return p;
    }
}

image_buffer
watermark (device_chain &chain, const image_buffer &input,
           const watermark_settings &p, const operation_context &context)
{
  if (!p.pixels)
    return input;
  const auto &frame = context.frame.bounds;
  auto layer = std::make_shared<Halide::Runtime::Buffer<const std::uint32_t>> (
      p.pixels->data (), frame.width, frame.height);
  layer->set_min (frame.x, frame.y);
  const auto r = input.bounds ();
  layer->crop (0, r.x, r.width);
  layer->crop (1, r.y, r.height);
  return invoke_image (chain, r, input.format (), input.grid (),
                       kernels::cairo_over, input, layer, p.opacity / 100.f);
}
}
