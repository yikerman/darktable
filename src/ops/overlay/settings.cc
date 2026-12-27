/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/overlay/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
using s = overlay_settings;

static void
_upgrade (operation_fields &fields)
{
  fields.emplace ("source", 1);
  fields.emplace ("opacity", 100.f);
  fields.emplace ("rotation", 0.f);
  fields.emplace ("scale", 100.f);
  fields.emplace ("scale_base", 0);
  fields.emplace ("scale_img", 2);
  fields.emplace ("scale_svg", 0);
  fields.emplace ("alignment", 0);
  fields.emplace ("xoffset", 0.f);
  fields.emplace ("yoffset", 0.f);
}

static std::optional<layer_filter>
_filter (const operation_values &values)
{
  const auto source = overlay_source (values.get<int> ("source"));
  if (source == overlay_source::stage)
    return {};
  const bool current = source == overlay_source::current;
  return layer_filter{
    current,
    [] (std::string_view name, bool after, bool self)
      {
        return (self && (name == "overlay" || name == "enlargecanvas"))
               || (after && name != "crop" && name != "ashift");
      }
  };
}

overlay_placement
s::placement (const operation_frame &frame, pixel_rect marker) const
{
  const float iw = frame.bounds.width, ih = frame.bounds.height;
  const float w = marker.width, h = marker.height;
  float xbase = iw, ybase = ih;
  const std::array lengths{ iw, ih, std::max (iw, ih), std::min (iw, ih) };
  float ratio = 1;
  switch (scale_base)
    {
    case overlay_scale::image:
      if (source != overlay_source::stage)
        ratio = w > h ? iw / w : ih / h;
      break;
    case overlay_scale::longer:
    case overlay_scale::shorter:
      xbase = ybase = scale_base == overlay_scale::longer ? std::max (iw, ih)
                                                          : std::min (iw, ih);
      ratio = xbase / std::max (w, h);
      break;
    case overlay_scale::height:
      ratio = ih / h;
      break;
    case overlay_scale::advanced:
      ratio = lengths[std::size_t (scale_img)]
              / (scale_svg == marker_axis::width ? w : h);
      break;
    }
  ratio *= scale / 100.f;
  float rate = std::min (1.f, ratio);
  if (source != overlay_source::stage && frame.facts)
    {
      auto box = frame.facts->full;
      if (w != h && (w < h) != (box.width < box.height))
        std::swap (box.width, box.height);
      rate = std::min ({ rate, box.width / w, box.height / h });
    }
  const auto mw = int (std::round (w * rate)),
             mh = int (std::round (h * rate));
  const int taps
      = mw >= 3 && mh >= 3 && (mw != marker.width || mh != marker.height)
            ? int (std::ceil (6. * marker.width / mw))
            : 0;
  return { ratio, xbase, ybase, mw, mh, taps };
}

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  if (!frame.layer_bounds)
    return {};
  const auto marker = *frame.layer_bounds;
  const auto layout = p.placement (frame, marker);
  if (!layout.taps)
    return {};
  // resample materializes horizontal rows, both tables and the mip
  const std::size_t w = layout.width, h = layout.height;
  const auto pixels = std::size_t (frame.bounds.width) * frame.bounds.height;
  return { .fixed_bytes
           = 4 * sizeof (float) * w * marker.height
             + (sizeof (float) + sizeof (int)) * (w + h) * layout.taps,
           .managed_bytes_per_pixel
           = (4 * sizeof (float) * w * h + pixels - 1) / pixels };
}

extern const operation_spec overlay_spec = operation_definition<s>{
  .label = N_ ("composite"),
  .model = color_model::rgb,
  .fields
  = { { .key = "layer",
        .value = &s::layer,
        .label = N_ ("picture"),
        .hidden = true },
      { .key = "source",
        .value = &s::source,
        .label = N_ ("source"),
        .choices
        = { N_ ("image"), N_ ("original stage"), N_ ("current image") },
        .hidden = true },
      { .key = "opacity",
        .value = &s::opacity,
        .label = N_ ("opacity"),
        .max = 100,
        .tooltip = N_ ("the opacity of the overlay"),
        .suffix = "%" },
      { .key = "rotation",
        .value = &s::rotation,
        .label = N_ ("rotation"),
        .min = -180,
        .max = 180,
        .tooltip = N_ ("the rotation of the overlay"),
        .suffix = "°" },
      { .key = "scale",
        .value = &s::scale,
        .label = N_ ("scale"),
        .min = 1,
        .max = 500,
        .tooltip = N_ ("the scale of the overlay"),
        .soft_max = 100,
        .suffix = "%" },
      { .key = "scale_base",
        .value = &s::scale_base,
        .label = N_ ("scale on"),
        .choices = { N_ ("image"), N_ ("larger border"), N_ ("smaller border"),
                     N_ ("height"), N_ ("advanced options") },
        .tooltip = N_ ("choose how to scale the overlay\n"
                       "• image: scale overlay relative to whole image\n"
                       "• larger border: scale larger overlay border relative "
                       "to larger image border\n"
                       "• smaller border: scale larger overlay border "
                       "relative to smaller image border\n"
                       "• height: scale overlay height to image height\n"
                       "• advanced options: choose overlay and image "
                       "dimensions independently") },
      { .key = "scale_img",
        .value = &s::scale_img,
        .label = N_ ("scale marker to"),
        .choices = { N_ ("image width"), N_ ("image height"),
                     N_ ("larger image border"), N_ ("smaller image border") },
        .tooltip = N_ (
            "reference image dimension against which to scale the overlay") },
      { .key = "scale_svg",
        .value = &s::scale_svg,
        .label = N_ ("scale marker reference"),
        .choices = { N_ ("marker width"), N_ ("marker height") },
        .tooltip = N_ ("overlay dimension to scale") },
      { .key = "alignment",
        .value = &s::alignment,
        .label = N_ ("alignment"),
        .max = 8,
        .hidden = true },
      { "xoffset", &s::xoffset, N_ ("x offset"), -1, 1, .001, 3 },
      { "yoffset", &s::yoffset, N_ ("y offset"), -1, 1, .001, 3 } },
  .memory = _memory,
  .valid =
      [] (const s &p)
    {
      return p.source != overlay_source::current || p.layer == layer_source{};
    },
  .order = 16.7,
  .upgrades = { _upgrade },
  .filter_layer = _filter
};
}
