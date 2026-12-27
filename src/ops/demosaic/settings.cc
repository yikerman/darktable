/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/demosaic/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"

#include <algorithm>

namespace dt::ops
{
bool
demosaic_settings::valid (input_kind input) const
{
  if (input == input_kind::rgb || input == input_kind::linear_raw)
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

float
capture_sensitivity (const input_facts &facts)
{
  const float base = facts.white > 14000  ? .3f
                     : facts.white > 4096 ? .32f
                                          : .4f;
  return base - .000125f * (600 - std::clamp (facts.iso, 100.f, 1000.f));
}

static std::optional<demosaic_settings>
_initial (const input_facts &facts)
{
  if (!facts.mosaic ())
    return {};
  auto p = default_demosaic (facts.kind ());
  p.sensitivity = capture_sensitivity (facts);
  return p;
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
_reach (const demosaic_settings &p)
{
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
      return {};
    }
  if (p.greens == green_match::local || p.greens == green_match::both)
    radius += 2;
  if (p.dual () && p.dual_threshold > 0)
    {
      radius += 6;
      floats += 18;
    }
  if (p.sharpen)
    {
      const int passes = demosaic_passes (p);
      radius += 8 * (1 + passes);
      floats += 9 + 2 * passes;
    }
  if (!p.dual ())
    {
      radius += p.smooth;
      floats += 4 * p.smooth;
    }
  return { radius, floats * 2 * sizeof (float) };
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
  if (p.measures ())
    return frame.bounds;
  if (frame.facts->fuji_rotation_pos)
    return source_area (_geometry (p, frame), frame.bounds, window,
                        _reach (p).radius + 2);
  return tag<space::input> (
      grid_map (frame.bounds, frame.facts->exif_orientation)
          .required (window, _reach (p).radius)
          .value ());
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
            "passthrough (monochrome)", "photosite color" } },
      { .key = "greens",
        .value = &s::greens,
        .label = "match greens",
        .choices = { "disabled", "local average", "full average",
                     "full and local average" } },
      { "median", &s::median, "edge threshold", 0, 1, 0, 3 },
      { "dual_threshold", &s::dual_threshold, "dual threshold" },
      { "smooth", &s::smooth, "color smoothing", 0, 5, 1, 0 },
      { .key = "refine",
        .value = &s::refine,
        .label = "LMMSE refine",
        .choices = { "basic", "median", "3x median", "refine and medians",
                     "2x refine and medians" } },
      { .key = "fdc_iso",
        .value = &s::fdc_iso,
        .label = "FDC crossover ISO",
        .max = 1e7,
        .step = 100,
        .digits = 0,
        .soft_max = 12800 },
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
      { "gain_map", &s::gain_map, "DNG gain map" } },
  .needs = _needs,
  .memory = [] (const s &p, const operation_frame &frame) -> operation_memory
    {
      const auto &map = frame.facts->post_gain;
      return { .bytes_per_pixel = _reach (p).bytes_per_pixel,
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
  .monochrome
  = [] (const s &p) { return p.method == reconstruction::monochrome; }
};
}
