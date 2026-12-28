/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/borders/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
namespace
{
int
_basis (border_basis basis, pixel_rect input, bool constant)
{
  switch (basis)
    {
    case border_basis::automatic:
      return constant ? std::max (input.width, input.height) : input.width;
    case border_basis::width:
      return input.width;
    case border_basis::height:
      return input.height;
    case border_basis::shorter:
      return std::min (input.width, input.height);
    case border_basis::longer:
      return std::max (input.width, input.height);
    }
  std::unreachable ();
}

frame_change
_geometry (const borders_settings &p, const operation_frame &frame)
{
  const auto [canvas, image]
      = p.layout (frame.bounds, frame.scale, frame.native);
  const double dx = double (image.x) - frame.bounds.x;
  const double dy = double (image.y) - frame.bounds.y;
  return { tag<space::output> (canvas),
           [dx, dy] (point_in<space::input> q) -> point_in<space::output>
             { return { q.x + dx, q.y + dy }; },
           [dx, dy] (point_in<space::output> q) -> point_in<space::input>
             { return { q.x - dx, q.y - dy }; } };
}

input_area
_needs (const borders_settings &p, const operation_frame &frame,
        output_area window)
{
  const auto picture
      = p.layout (frame.bounds, frame.scale, frame.native).image;
  const int left = std::clamp (window.x - picture.x, 0, picture.width - 1);
  const int top = std::clamp (window.y - picture.y, 0, picture.height - 1);
  const int right = std::clamp (window.x + window.width - picture.x, left + 1,
                                picture.width);
  const int bottom = std::clamp (window.y + window.height - picture.y, top + 1,
                                 picture.height);
  return { frame.bounds.x + left, frame.bounds.y + top, right - left,
           bottom - top };
}

bool
_valid (const borders_settings &p)
{
  return (p.aspect == borders_settings::constant_border
          || p.aspect == borders_settings::image_aspect || p.aspect >= 1);
}
}

border_layout
borders_settings::layout (pixel_rect input, double scale,
                          std::optional<pixel_rect> native) const
{
  // a reduced portrait can be square. decide orientation in the original
  const auto frame = native.value_or (input);
  const double rate = native ? 1 : scale;
  const bool constant = aspect == constant_border;
  const double base = _basis (basis, frame, constant) / rate;
  const double w = frame.width / rate, h = frame.height / rate;
  const double factor = 1. / (1. - size);
  double outer_width, outer_height;
  if (constant)
    {
      const double pad = std::round (base * factor) - base;
      outer_width = w + pad;
      outer_height = h + pad;
    }
  else
    {
      const double original = double (frame.width) / frame.height;
      const bool portrait
          = orientation == border_orientation::portrait
            || (orientation == border_orientation::automatic && original < 1);
      const double ratio = aspect == image_aspect
                               ? std::max (original, 1 / original)
                               : aspect;
      const double requested = portrait ? 1 / ratio : ratio;
      const double padding = base * (factor - 1);
      // choose the axis that controls containment at the requested aspect
      if (requested < original || (requested == original && original >= 1))
        {
          outer_width = std::round (w + padding);
          outer_height = std::round (outer_width / requested);
        }
      else
        {
          outer_height = std::round (h + padding);
          outer_width = std::round (outer_height * requested);
        }
    }
  const auto limit
      = std::min (double (INT_MAX), 3. * std::max (input.width, input.height));
  // round in the original frame before projecting padding onto the sampled
  // grid
  const auto extent = [limit, scale] (double outer, double inner, int sampled)
    {
      return int (std::clamp (sampled + std::ceil ((outer - inner) * scale),
                              double (sampled), limit));
    };
  const int width = extent (outer_width, w, input.width);
  const int height = extent (outer_height, h, input.height);
  return {
    { 0, 0, width, height },
    { int (std::round ((width - input.width) * double (horizontal_offset))),
      int (std::round ((height - input.height) * double (vertical_offset))),
      input.width, input.height }
  };
}

using s = borders_settings;
extern const operation_spec borders_spec = operation_definition<s>{
  .label = N_ ("framing"),
  .model = color_model::rgb,
  .fields
  = { { .key = "basis",
        .value = &s::basis,
        .label = N_ ("basis"),
        .choices = { N_ ("auto"), N_ ("width"), N_ ("height"), N_ ("shorter"),
                     N_ ("longer") },
        .tooltip = N_ ("which dimension to use for the size calculation") },
      { .key = "size",
        .value = &s::size,
        .label = N_ ("border size"),
        .max = .5,
        .digits = 2,
        .display_scale = 100,
        .tooltip = N_ ("size of the border in percent of the chosen basis"),
        .suffix = "%" },
      { .key = "aspect",
        .value = &s::aspect,
        .label = N_ ("aspect ratio"),
        .min = -1,
        .max = 3,
        .digits = 2,
        .tooltip = N_ ("set the custom aspect ratio\n(right-click to enter "
                       "number or w:h)"),
        .hidden = true },
      { .key = "orientation",
        .value = &s::orientation,
        .label = N_ ("orientation"),
        .choices = { N_ ("auto"), N_ ("portrait"), N_ ("landscape") },
        .tooltip = N_ ("aspect ratio orientation of the image with border") },
      { .key = "horizontal_offset",
        .value = &s::horizontal_offset,
        .label = N_ ("horizontal offset"),
        .digits = 2,
        .tooltip = N_ ("custom horizontal position") },
      { .key = "vertical_offset",
        .value = &s::vertical_offset,
        .label = N_ ("vertical offset"),
        .digits = 2,
        .tooltip = N_ ("custom vertical position") },
      { .key = "frame_size",
        .value = &s::frame_size,
        .label = N_ ("frame line size"),
        .digits = 2,
        .display_scale = 100,
        .tooltip
        = N_ ("size of the frame line in percent of min border width"),
        .suffix = "%" },
      { .key = "frame_offset",
        .value = &s::frame_offset,
        .label = N_ ("frame line offset"),
        .digits = 2,
        .display_scale = 100,
        .tooltip = N_ ("offset of the frame line beginning on image side"),
        .suffix = "%" },
      { .key = "color",
        .value = &s::color,
        .label = N_ ("border color"),
        .hidden = true },
      { .key = "frame_color",
        .value = &s::frame_color,
        .label = N_ ("frame line color"),
        .hidden = true } },
  .needs = _needs,
  .geometry = _geometry,
  .valid = _valid,
  .output_effect = true,
  .order = 76,
  .presets = { { N_ ("15:10 postcard white"), { .aspect = 1.5f } },
               { N_ ("15:10 postcard black"),
                 { .aspect = 1.5f,
                   .color = { 0, 0, 0 },
                   .frame_color = { 1, 1, 1 } } } }
};
}
