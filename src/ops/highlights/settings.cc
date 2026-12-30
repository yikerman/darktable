/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/highlights/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = highlights_settings;
using enum highlight_method;

highlight_method
s::method (input_kind kind) const
{
  if ((kind == input_kind::linear_raw && mode != highlight_method::clip)
      || (kind == input_kind::xtrans && mode == laplacian))
    return opposed;
  if (kind == input_kind::bayer || kind == input_kind::xtrans)
    return mode;
  return highlight_method::clip;
}

sensor_levels
s::saturation (input_kind kind, const sensor_levels &input) const
{
  const auto active = method (kind);
  if (active == opposed || active == laplacian || active == segments)
    return input;
  const auto level
      = kind == input_kind::linear_raw
            ? std::max (1.f, std::min ({ input[0], input[1], input[2] }))
            : std::max ({ 1.f, input[0], input[1], input[2] });
  return { level, level, level, input[3] };
}

static std::optional<initial_settings<s>>
_initial (const input_facts &facts)
{
  if (!facts.traits ().color_sensor ())
    return {};
  return initial_settings{ s{
      .mode = facts.kind () == input_kind::four_color ? clip : opposed,
      .clip = std::min (s{}.clip, facts.linear_response_limit) } };
}

// the clipping indicator compares each site to the selected method's
// threshold without running its reconstruction
static highlight_method
_support (const s &p, const operation_frame &frame)
{
  if (frame.view
      && frame.view->as<highlights_view> ().mask == highlight_mask::clipped)
    return clip;
  return p.method (frame.facts->kind ());
}

static input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  if (frame.raster)
    window = grown (window, 4, tag<space::output> (pixel_rect (frame.bounds)));
  switch (_support (p, frame))
    {
    case clip:
      return next (window);
    case lch:
      return around (window, frame.facts->xtrans ? 2 : 1, frame);
    default:
      return frame.bounds;
    }
}

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  const auto method = _support (p, frame);
  switch (method)
    {
    case clip:
    case lch:
      return {};
    case inpaint:
      return { .bytes_per_pixel = 32 };
    case laplacian:
      // two full RGBA images and six quarter-resolution bands, plus box scans
      return { .bytes_per_pixel = 48,
               .fixed_bytes = 4096,
               .managed_bytes_per_pixel = 38 };
    case opposed:
    case segments:
      {
        const auto width = std::size_t (frame.bounds.width);
        const auto columns = 7 * sizeof (float) * width;
        if (method == opposed)
          {
            // even a narrow crop needs a whole mask cell and a whole stripe
            const auto height = std::size_t (frame.bounds.height);
            const auto cells
                = std::max (width / 3, 1uz) * std::max (height / 3, 1uz);
            const auto stripes = (height + 63) / 64;
            return { .fixed_bytes = 16 + 2 * sizeof (std::int32_t) * cells
                                    + columns * (1 + stripes) };
          }
        // one full mosaic, 3x3 cells for masks, component topology and
        // recovery
        return { .bytes_per_pixel = 16,
                 .fixed_bytes = 65536 + columns,
                 .managed_bytes_per_pixel = 16 };
      }
    }
  std::unreachable ();
}

extern const operation_spec highlights_spec = operation_definition<s>{
  .label = N_ ("highlight reconstruction"),
  .model = color_model::none,
  .fields
  = { { .key = "mode",
        .value = &s::mode,
        .label = N_ ("method"),
        .choices = { N_ ("clip highlights"), N_ ("reconstruct in LCh"),
                     N_ ("reconstruct color"), N_ ("guided laplacians"),
                     N_ ("segmentation based"), N_ ("inpaint opposed") },
        .tooltip = N_ ("highlight reconstruction method"),
        .hidden = true },
      { .key = "clip",
        .value = &s::clip,
        .label = N_ ("clipping threshold"),
        .max = 2,
        .digits = 3,
        .tooltip
        = N_ ("manually adjust the clipping threshold mostly used against "
              "magenta highlights.\nyou might use this for tuning "
              "'laplacian', 'inpaint opposed' or 'segmentation' "
              "modes,\nespecially if camera white point is incorrect") },
      { .key = "combine",
        .value = &s::combine,
        .label = N_ ("combine"),
        .max = 8,
        .step = 1,
        .digits = 0,
        .tooltip
        = N_ ("combine closely related clipped segments by morphological "
              "operations.\nthis often leads to improved color reconstruction "
              "for tiny segments before dark background") },
      { .key = "candidating",
        .value = &s::candidating,
        .label = N_ ("candidating"),
        .digits = 0,
        .display_scale = 100,
        .tooltip
        = N_ ("select inpainting after segmentation analysis.\nincrease to "
              "favor candidates found in segmentation analysis, decrease for "
              "opposed means inpainting"),
        .suffix = "%" },
      { .key = "recovery",
        .value = &s::recovery,
        .label = N_ ("rebuild"),
        .choices = { N_ ("off"), N_ ("generic"), N_ ("flat generic"),
                     N_ ("small segments"), N_ ("large segments"),
                     N_ ("flat small segments"), N_ ("flat large segments") },
        .tooltip = N_ (
            "approximate lost data in regions with all photosites clipped, "
            "the effect depends on segment size and border gradients.\nchoose "
            "a mode tuned for segment size or the generic mode that tries to "
            "find best settings for every segment.\nsmall means areas with a "
            "diameter less than 25 pixels, large is best for greater than "
            "100.\nthe flat modes ignore narrow unclipped structures (like "
            "powerlines) to keep highlights rebuilt and avoid gradients") },
      { .key = "strength",
        .value = &s::strength,
        .label = N_ ("strength"),
        .digits = 0,
        .display_scale = 100,
        .tooltip = N_ ("set strength of rebuilding in regions with all "
                       "photosites clipped"),
        .suffix = "%" },
      { .key = "noise_level",
        .value = &s::noise_level,
        .label = N_ ("noise level"),
        .max = .5,
        .digits = 3,
        .tooltip
        = N_ ("add noise to visually blend the reconstructed areas\ninto the "
              "rest of the noisy image. useful at high ISO") },
      { .key = "iterations",
        .value = &s::iterations,
        .label = N_ ("iterations"),
        .min = 1,
        .max = 256,
        .step = 1,
        .digits = 0,
        .tooltip
        = N_ ("increase if magenta highlights don't get fully corrected\neach "
              "new iteration brings a performance penalty") },
      { .key = "solid_color",
        .value = &s::solid_color,
        .label = N_ ("inpaint a flat color"),
        .digits = 0,
        .display_scale = 100,
        .tooltip = N_ ("increase if magenta highlights don't get fully "
                       "corrected.\nthis may produce non-smooth boundaries "
                       "between valid and clipped regions"),
        .suffix = "%" },
      { .key = "scales",
        .value = &s::scales,
        .label = N_ ("diameter of reconstruction"),
        .choices
        = { N_ ("2 px"), N_ ("4 px"), N_ ("8 px"), N_ ("16 px"), N_ ("32 px"),
            N_ ("64 px"), N_ ("128 px (slow)"), N_ ("256 px (slow)"),
            N_ ("512 px (very slow)"), N_ ("1024 px (very slow)"),
            N_ ("2048 px (insanely slow)"), N_ ("4096 px (insanely slow)") },
        .tooltip = N_ ("increase to correct larger clipped areas.\nlarge "
                       "values bring huge performance penalties") } },
  .needs = _needs,
  .memory =
      [] (const s &p, const operation_frame &frame)
    {
      auto memory = _memory (p, frame);
      if (frame.raster)
        memory.bytes_per_pixel
            = std::max (memory.bytes_per_pixel, 2 * sizeof (float));
      return memory;
    },
  .accepts_rgb = true,
  .sensor_blend = true,
  .writes_raster = true,
  .order = 4,
  .initial = _initial,
  .saturation
  = [] (const s &p, const operation_frame &frame, const sensor_levels &input)
    { return p.saturation (frame.facts->kind (), input); },
  .reading = reading_domain::summary,
  .view = parameters<highlights_view> (
      { { .key = "mask",
          .value = &highlights_view::mask,
          .label = N_ ("show mask"),
          .choices = { N_ ("off"), N_ ("combine"), N_ ("candidating"),
                       N_ ("strength"), N_ ("clipped") } } }),
  .view_kind = view_result::tiled_picture,
  .instances = instance_policy::single
};
}
