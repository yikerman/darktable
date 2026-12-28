/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"
#include "ir/request.h"

namespace dt::ops
{
using s = rasterfile_settings;
extern const operation_spec rasterfile_spec = operation_definition<s>{
  .label = N_ ("external raster masks"),
  .model = color_model::none,
  .fields
  = { { .key = "mode",
        .value = &s::mode,
        .label = N_ ("mode"),
        .choices = { N_ ("all RGB channels"), N_ ("only red"),
                     N_ ("only green"), N_ ("only blue"), N_ ("red and green"),
                     N_ ("red and blue"), N_ ("green and blue") },
        .tooltip = N_ ("select the RGB channels taken into account when a "
                       "color file is imported") },
      { .key = "source",
        .value = &s::source,
        .label = N_ ("raster mask"),
        .hidden = true },
      { .key = "width",
        .value = &s::width,
        .label = N_ ("mask width"),
        .max = INT_MAX / (4 * sizeof (float)),
        .hidden = true },
      { .key = "height",
        .value = &s::height,
        .label = N_ ("mask height"),
        .max = INT_MAX / (4 * sizeof (float)),
        .hidden = true },
      { .key = "file",
        .value = &s::file,
        .label = N_ ("mask file"),
        .hidden = true } },
  .needs =
      [] (const s &, const operation_frame &frame, output_area window)
    {
      return frame.render && frame.render->view ? frame.bounds : next (window);
    },
  .memory =
      [] (const s &p, const operation_frame &frame)
    {
      const bool view = frame.render && frame.render->view;
      if (!view && !frame.raster)
        return operation_memory{};
      // orienting a bottom-up float file needs two RGBA images
      const auto bytes = std::size_t (p.width) * p.height * sizeof (float);
      return operation_memory{ .bytes_per_pixel
                               = view && frame.facts->mosaic () ? 16u : 0u,
                               .fixed_bytes
                               = bytes * (p.file.empty () ? 1 : 8),
                               .managed_bytes_per_pixel = sizeof (float) };
    },
  .valid =
      [] (const s &p)
    {
      if (!p.source)
        return p.width == 0 && p.height == 0 && p.file.empty ();
      return p.width > 0 && p.height > 0
             && std::size_t (p.width) * p.height
                    <= INT_MAX / (4 * sizeof (float))
             && !p.file.contains ('/') && !p.file.contains ('\\');
    },
  .accepts_rgb = true,
  .writes_raster = true,
  .order = 3.1,
  .view = parameters<rasterfile_view> ({})
};
}
