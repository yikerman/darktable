/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/cacorrect/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"
#include "ir/request.h"
#include "ops/cacorrect/fit.h"

namespace dt::ops
{
std::optional<ca_grid>
ca_grid::for_frame (const operation_frame &frame)
{
  const ca_grid grid (frame.bounds);
  if (frame.monochrome || frame.facts->kind () != input_kind::bayer
      || grid.width < 2 || grid.height < 2 || grid.size () < 10)
    return {};
  return grid;
}

static void
_keep_fit (operation_fields &fields)
{
  fields.emplace ("legacy_fit", true);
}

using s = cacorrect_settings;
extern const operation_spec cacorrect_spec = operation_definition<s>{
  .label = N_ ("raw chromatic aberrations"),
  .model = color_model::none,
  .fields = { { .key = "iterations",
                .value = &s::iterations,
                .label = N_ ("iterations"),
                .choices = { N_ ("once"), N_ ("twice"), N_ ("three times"),
                             N_ ("four times"), N_ ("five times") },
                .tooltip = N_ ("iteration runs, default is twice") },
              { .key = "avoidshift",
                .value = &s::avoidshift,
                .label = N_ ("avoid colorshift"),
                .tooltip = N_ (
                    "activate colorshift correction for blue & red channels"),
                .hidden = true },
              { .key = "legacy_fit",
                .value = &s::legacy_fit,
                .label = N_ ("legacy sparse fit"),
                .implicit = true } },
  .needs = [] (const s &, const operation_frame &frame, output_area window)
    { return ca_grid::for_frame (frame) ? frame.bounds : next (window); },
  .memory = [] (const s &p, const operation_frame &frame) -> operation_memory
    {
      const auto grid = ca_grid::for_frame (frame);
      if (!grid)
        return {};
      // mirrored raw samples and column reductions, or two Gaussian scans.
      // reserve the padded residual and one intermediate sensor separately
      return { .bytes_per_pixel = (p.avoidshift ? 3u : 2u) * sizeof (float),
               .fixed_bytes = 16 * grid->size () * sizeof (float),
               .managed_bytes_per_pixel
               = (p.avoidshift || p.iterations != s::passes::once ? 3u : 2u)
                 * sizeof (float) };
    },
  .reads = picture::mosaic,
  .gives = picture::mosaic,
  .order = 5,
  .upgrades = { _keep_fit },
  .instances = instance_policy::single,
  .purpose_variant = [] (const s &p, render_purpose purpose)
    { return purpose == render_purpose::preview && p.avoidshift; }
};
}
