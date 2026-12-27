/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/projective.h"
#include "runtime/operation.h"
#include "runtime/spatial.h"
#include "settings.h"

namespace dt::ops
{
ashift_settings
ashift_defaults (const metadata_fields &camera)
{
  ashift_settings p;
  const auto get = [&] (const char *key, float &value, double low, double high)
    {
      if (auto i = camera.find (key); i != camera.end ())
        if (const auto n = fact_number (i->second);
            n && *n >= low && *n <= high)
          value = float (*n);
    };
  get ("focal_length", p.f_length, 1, 2000);
  get ("crop_factor", p.crop_factor, .5, 10);
  return p;
}

image_buffer
ashift (device_chain &chain, const image_buffer &input,
        const ashift_settings &p, const operation_context &context)
{
  const auto warp
      = resolve_ashift (p, context.frame.bounds, context.frame.scale);
  if (!warp)
    return window_of (chain, input, context.window);
  auto output
      = chain.allocate (context.window, input.format (), input.grid ());
  const auto &[a, b, c, d, e, f, g, h, i] = warp->reverse;
  const auto filter = context.filters.warp;
  chain.submit (kernels::projective, input, float (a), float (b), float (c),
                float (d), float (e), float (f), float (g), float (h),
                float (i), 0.f, 0.f, 1.f, filter_width (filter),
                is_lanczos (filter), output);
  return output;
}
}
