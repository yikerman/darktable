/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/demosaic/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"
#include "ir/request.h"

#include <algorithm>

namespace dt::ops
{
bool
demosaic_settings::valid (input_kind input) const
{
  if (input < input_kind::bayer || input > input_kind::monochrome)
    return false;
  if (input == input_kind::monochrome && method != reconstruction::monochrome)
    return false;
  if (input == input_kind::four_color
      && ((!passthrough () && method != reconstruction::vng4) || sharpen
          || smooth))
    return false;
  return (passthrough ()
          || (input == input_kind::xtrans) == (method >= reconstruction::vng))
         && (input == input_kind::bayer || greens == green_match::none);
}

demosaic_settings
default_demosaic (input_kind input)
{
  if (input == input_kind::xtrans)
    return { reconstruction::markesteijn };
  if (input == input_kind::four_color)
    return { reconstruction::vng4 };
  if (input == input_kind::monochrome)
    return { reconstruction::monochrome };
  return { reconstruction::rcd };
}

static demosaic_settings
_adapt (demosaic_settings p, std::optional<input_kind> from, input_kind to)
{
  using enum reconstruction;
  if (to != input_kind::bayer)
    p.greens = green_match::none;
  if (to == input_kind::four_color)
    {
      p.sharpen = false;
      p.smooth = 0;
    }
  // 568e41788a src/iop/demosaic.c:66-77 distinguishes the two passthrough
  // families. Older presets only carry the shared method
  const bool other_family
      = p.passthrough () && from
        && ((*from == input_kind::xtrans) != (to == input_kind::xtrans)
            || (*from == input_kind::monochrome
                && to == input_kind::four_color));
  if (!other_family && p.valid (to))
    return p;
  if (p.dual () && to == input_kind::bayer)
    p.method = rcd_dual;
  else if (p.dual () && to == input_kind::xtrans)
    p.method = markesteijn_dual;
  else
    p.method = default_demosaic (to).method;
  return p;
}

float
capture_sensitivity (const input_facts &facts)
{
  // keep the subtractions in capture.c:59-71 before truncating to hundredths
  float base = .4f;
  if (facts.white > 4096)
    base -= .08f;
  if (facts.white > 14000)
    base -= .02f;
  const float iso = (600 - std::clamp (facts.iso, 100.f, 1000.f)) / 100;
  return base - .0125f * iso;
}

static std::optional<initial_settings<demosaic_settings>>
_initial (const input_facts &facts)
{
  if (!facts.mosaic ())
    return {};
  auto p = default_demosaic (facts.kind ());
  p.sensitivity = capture_sensitivity (facts);
  return initial_settings{ p };
}

// number of deconvolution passes
int
demosaic_passes (const demosaic_settings &p)
{
  const int n = p.iterations;
  return n + int (.000065f * n * n * n * n);
}

struct demosaic_reach
{
  int radius = 0;
  std::size_t bytes_per_pixel = 0;
};

static demosaic_reach
_interpolation (const demosaic_settings &p, const operation_frame &frame)
{
  if (frame.monitor_codes)
    return { 1, 0 };
  int radius = 0;
  std::size_t floats = 8;
  using enum reconstruction;
  switch (p.method)
    {
    case ppg:
      radius = p.median > 0 ? 7 : 4;
      break;
    case rcd:
    case rcd_dual:
      radius = 10;
      floats = 12;
      break;
    // AMaZE restarts its scans in 128-sample blocks with a 16-sample halo
    case amaze:
    case amaze_dual:
      radius = 144;
      floats = 80;
      break;
    case lmmse:
      radius = 20;
      floats = 48;
      break;
    case vng:
    case vng4:
      radius = 2;
      floats = 16;
      break;
    case markesteijn:
      radius = 12;
      floats = 64;
      break;
    case markesteijn3:
    case markesteijn_dual:
      radius = 17;
      floats = 96;
      break;
    case fdc:
      radius = 13;
      floats = 64;
      break;
    case monochrome:
    case photosites:
      if (!p.sharpen || !p.supports_capture (frame.facts->kind ()))
        return {};
      break;
    }
  if (p.greens == green_match::local || p.greens == green_match::both)
    radius += 2;
  if (p.dual ()
      && (p.dual_threshold > 0
          || (frame.render && frame.render->mask_view ())))
    {
      radius += 6;
      floats += 18;
    }
  if (!p.dual () && !p.passthrough ())
    {
      radius += p.smooth;
      floats += 4 * p.smooth;
    }
  return { radius, floats * 2 * sizeof (float) };
}

static demosaic_reach
_reach (const demosaic_settings &p, const operation_frame &frame)
{
  auto reach = _interpolation (p, frame);
  if (p.sharpen && p.supports_capture (frame.facts->kind ()))
    {
      const int passes = demosaic_passes (p);
      reach.radius += 8 * (1 + passes);
      reach.bytes_per_pixel += (9 + 2 * passes) * 2 * sizeof (float);
    }
  return reach;
}

// the picture follows the orientation that the camera recorded
static frame_change
_geometry (const demosaic_settings &, const operation_frame &frame)
{
  return frame.facts->sensor_geometry (frame.bounds);
}

static input_area
_needs (const demosaic_settings &p, const operation_frame &frame,
        output_area window)
{
  const auto kind = frame.facts->kind ();
  if (p.measures (kind, frame.monitor_codes))
    return frame.bounds;
  const auto reach = _reach (p, frame);
  auto area = frame.facts->fuji_rotation_pos
                  ? source_area (_geometry (p, frame), frame.bounds, window,
                                 reach.radius + 2)
                  : tag<space::input> (
                        grid_map (frame.bounds, frame.facts->exif_orientation)
                            .required (window, reach.radius)
                            .value ());
  if (frame.before_scan
      && (p.method == reconstruction::rcd
          || p.method == reconstruction::rcd_dual))
    {
      // the CPU schedule specializes the blocks touching an edge. preserve
      // their phase and keep artificial edges one block away
      // (kernels/demosaic.cc:192)
      const auto align
          = [] (int &begin, int &extent, int origin, int size, int block)
        {
          const auto first = std::int64_t (begin) - origin;
          const auto past = first + extent;
          const auto low
              = std::max<std::int64_t> (0, first / block - 1) * block;
          const auto high = std::min<std::int64_t> (
              size, ((past - 1) / block + 2) * block);
          begin = int (origin + low);
          extent = int (high - low);
        };
      align (area.x, area.width, frame.bounds.x, frame.bounds.width, 128);
      align (area.y, area.height, frame.bounds.y, frame.bounds.height, 64);
    }
  return area;
}

using s = demosaic_settings;
extern const operation_spec demosaic_spec = operation_definition<s>{
  .label = "demosaic",
  .model = color_model::none,
  .fields
  = { { .key = "method",
        .value = &s::method,
        .label = "method",
        .choices
        = { "PPG", "AMaZE", "VNG4", "RCD", "LMMSE", "RCD (dual)",
            "AMaZE (dual)", "VNG", "Markesteijn 1-pass", "Markesteijn 3-pass",
            "frequency domain chroma", "Markesteijn 3-pass (dual)",
            N_ ("passthrough (monochrome)"),
            N_ ("photosite color (debug)") } },
      { .key = "greens",
        .value = &s::greens,
        .label = "match greens",
        .choices = { "disabled", "local average", "full average",
                     "full and local average" } },
      { "median", &s::median, "edge threshold", 0, 1, 0, 3 },
      { "dual_threshold", &s::dual_threshold, "dual threshold" },
      { .key = "smooth",
        .value = &s::smooth,
        .label = N_ ("color smoothing"),
        .choices
        = { N_ ("disabled"), N_ ("once"), N_ ("twice"), N_ ("three times"),
            N_ ("four times"), N_ ("five times") } },
      { .key = "refine",
        .value = &s::refine,
        .label = "LMMSE refine",
        .choices = { N_ ("basic"), N_ ("median"), N_ ("3x median"),
                     N_ ("refine & medians"), N_ ("2x refine + medians") } },
      { .key = "fdc_iso",
        .value = &s::fdc_iso,
        .label = "FDC crossover ISO",
        .max = 1e7,
        .step = 100,
        .digits = 0,
        .soft_max = 12800,
        .hidden = true },
      { "sharpen", &s::sharpen, "capture sharpening" },
      { .key = "radius",
        .value = &s::radius,
        .label = "radius",
        .max = 1.5,
        .suffix = " px" },
      { "sensitivity", &s::sensitivity, "contrast sensitivity" },
      { .key = "boost",
        .value = &s::boost,
        .label = "corner boost",
        .max = 1.5,
        .suffix = " px" },
      { .key = "center",
        .value = &s::center,
        .label = "sharp center",
        .digits = 0,
        .display_scale = 100,
        .suffix = "%" },
      { "iterations", &s::iterations, "iterations", 1, 25, 1, 0 },
      { .key = "gain_map",
        .value = &s::gain_map,
        .label = "DNG gain map",
        .hidden = true } },
  .needs = _needs,
  .memory = [] (const s &p, const operation_frame &frame) -> operation_memory
    {
      const auto &map = frame.facts->post_gain;
      return { .bytes_per_pixel = _reach (p, frame).bytes_per_pixel,
               .fixed_bytes = p.gain_map && map
                                  ? 2 * sizeof (float) * map->values.size ()
                                  : 0 };
    },
  .geometry = _geometry,
  .reads = picture::mosaic,
  .gives = picture::rgb,
  .order = 8,
  .initial = _initial,
  .lacks =
      [] (const s &p, const input_traits &original)
    {
      return p.valid (original.kind) ? nullptr
                                     : N_ ("a sensor of another kind");
    },
  .adapt_mosaic = _adapt,
  .monochrome
  = [] (const s &p) { return p.method == reconstruction::monochrome; },
  .view = parameters<demosaic_view> (
      { { .key = "mask",
          .value = &demosaic_view::mask,
          .label = N_ ("show mask"),
          .choices = { N_ ("dual threshold"), N_ ("contrast sensitivity"),
                       N_ ("overall radius") } } }),
  .view_kind = view_result::mask,
  .instances = instance_policy::single,
  .preferred = [] (const preset_context &context)
    { return default_demosaic (context.kind); }
};
}
