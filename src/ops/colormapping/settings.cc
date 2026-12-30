/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"
#include <limits>

namespace dt::ops
{
using s = colormapping_settings;

static std::vector<float>
_save (const mapping_palette &p)
{
  if (p.clusters.empty ())
    return {};
  std::vector<float> values (p.cdf.begin (), p.cdf.end ());
  for (const auto &c : p.clusters)
    values.insert (values.end (),
                   { c.a, c.b, c.sigma_a, c.sigma_b, c.weight });
  return values;
}

static bool
_load (const std::vector<float> &v, mapping_palette &p)
{
  if (v.empty ())
    return true;
  if (v.size () <= p.bins || v.size () > p.bins + 5 * p.limit
      || (v.size () - p.bins) % 5)
    return false;
  std::ranges::copy_n (v.begin (), p.bins, p.cdf.begin ());
  if (p.cdf.front () < 0 || p.cdf.back () != p.bins - 1
      || !std::ranges::is_sorted (p.cdf)
      || !std::ranges::all_of (p.cdf,
                               [] (float x) { return std::trunc (x) == x; }))
    return false;
  double total = 0;
  for (std::size_t i = p.bins; i < v.size (); i += 5)
    {
      const auto &c = p.clusters.emplace_back (v[i], v[i + 1], v[i + 2],
                                               v[i + 3], v[i + 4]);
      if (c != mapping_cluster{}
          && (c.weight <= 0 || c.weight > 1 || c.sigma_a <= 0
              || c.sigma_b <= 0))
        return false;
      total += c.weight;
    }
  // discarding degenerate clusters can only reduce the total
  return total <= 1. + std::numeric_limits<float>::epsilon ()
         && std::ranges::is_sorted (p.clusters, {}, &mapping_cluster::weight);
}

static bool
_valid (const s &p)
{
  const auto fits = [&] (const mapping_palette &x)
    { return x.clusters.empty () || int (x.clusters.size ()) == p.n; };
  return fits (p.source) && fits (p.target);
}

static input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  return around (window, p.smooth () ? mapping_grid (frame).reach () : 0,
                 frame);
}

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  auto result
      = p.smooth () ? mapping_grid (frame).memory () : operation_memory{};
  if (p.active ())
    result.fixed_bytes
        += sizeof (float)
           * (mapping_palette::bins + 6 * mapping_palette::limit);
  return result;
}

extern const operation_spec colormapping_spec = operation_definition<s>{
  .label = N_ ("color mapping"),
  .model = color_model::lab,
  .fields
  = { { .key = "n",
        .value = &s::n,
        .label = N_ ("number of clusters"),
        .min = 1,
        .max = mapping_palette::limit,
        .step = 1,
        .digits = 0,
        .tooltip = N_ ("number of clusters to find in image. value change "
                       "resets all clusters") },
      { .key = "dominance",
        .value = &s::dominance,
        .label = N_ ("color dominance"),
        .max = 100,
        .tooltip = N_ ("how clusters are mapped. low values: based on color "
                       "proximity, high values: based on color dominance"),
        .suffix = "%" },
      { .key = "equalization",
        .value = &s::equalization,
        .label = N_ ("histogram equalization"),
        .max = 100,
        .tooltip = N_ ("level of histogram equalization"),
        .suffix = "%" },
      { .key = "source",
        .value = { &s::source, _save, _load },
        .label = N_ ("source clusters"),
        .hidden = true },
      { .key = "target",
        .value = { &s::target, _save, _load },
        .label = N_ ("target clusters"),
        .hidden = true } },
  .needs = _needs,
  .memory = _memory,
  .valid = _valid,
  .order = 38,
  .instances = instance_policy::single
};
}
