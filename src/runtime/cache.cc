/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/cache.h"
#include "dt_hl_copy_window_cpu.h"
#include "runtime/spatial.h"

#include <algorithm>
#include <stdexcept>

namespace dt
{
namespace
{
struct target_key
{
  dt_colorspaces_color_profile_type_t type;
  dt_iop_color_intent_t intent;
  bool bpc;
  float peak;
  std::optional<asset_id> profile;
  bool operator== (const target_key &) const = default;
};

target_key
_target (const bound_target &target)
{
  const auto &t = target.settings;
  return { t.type, t.intent, bool (t.bpc), t.peak,
           target.profile ? std::optional{ target.profile->id () }
                          : std::nullopt };
}

struct branch
{
  source_id source;
  input_kind input;
  dt_colorspaces_color_profile_type_t working;
  std::vector<instance> stack;
  std::map<mask_id, mask> masks;
  std::optional<float> camera_bias, highlight_bias;
  std::optional<bool> histogram;
  bool operator== (const branch &) const = default;
};

struct sensor_key
{
  bayer_pattern cfa;
  std::optional<std::array<std::uint8_t, 36>> xtrans;
  std::array<float, 4> black;
  float white;
  std::optional<std::array<float, 9>> xyz_to_camera;
  std::uint16_t illuminant;
  std::optional<std::array<float, 3>> neutral;
  float iso;
  std::optional<fourth_channel> fourth;
  bool operator== (const sensor_key &) const = default;
};
}

struct cache_key::inputs
{
  cache_stage stage;
  backend target;
  std::uint64_t algorithm;
  render_quality quality;
  image_decoder decoder;
  raw_backend raw;
  decode_quality decoded;
  pixel_rect full, active, decoded_bounds, region;
  sample_grid decoded_grid;
  sample_format decoded_format;
  int orientation;
  std::optional<sensor_key> sensor;
  std::optional<asset_id> embedded;
  std::optional<dt_colorspaces_color_profile_type_t> cicp;
  sample_format format;
  sample_grid grid;
  std::optional<mask_id> plane;
  std::optional<operation_view> view;
  bool detail;
  std::vector<branch> upstream;
  std::optional<float> peak;
  std::optional<target_key> delivery, proof, monitor;
  bool paper = false;
  precision depth = precision::f32;
  dither dithering = dither::none;
  bool operator== (const inputs &) const = default;
};

bool
cache_key::operator== (const cache_key &other) const
{
  return data == other.data || *data == *other.data;
}

cache_key
make_cache_key (const render_request &request, const decoded_image &original,
                cache_stage stage, backend target, std::uint64_t algorithm)
{
  const auto &closure = request.closure;
  const auto &o = request.options;
  const auto &f = original.facts;
  if (original.source != closure.root->source
      || (closure.root->input == input_kind::rgb
          && f.working != closure.root->working))
    throw std::invalid_argument ("cache input does not match edit");

  auto key = std::make_shared<cache_key::inputs> ();
  key->stage = stage;
  key->target = target;
  key->algorithm = algorithm;
  key->quality = o.quality;
  key->decoder = f.decoder;
  key->raw = f.backend;
  key->decoded = f.quality;
  key->full = f.full;
  key->active = f.active;
  key->orientation = f.exif_orientation;
  std::visit (
      [&] (const auto &pixels)
        {
          key->decoded_bounds = pixels.bounds ();
          key->decoded_format = pixels.format ();
          key->decoded_grid = pixels.grid ();
        },
      original.pixels);
  key->region = o.region;
  key->grid = o.grid;
  key->format = o.format;
  if (stage == cache_stage::working && o.format.role == channel_role::ink)
    key->format = { color_model::rgb, channel_role::alpha };
  key->plane = o.plane;
  key->view = o.view;
  key->detail = o.detail;
  if (f.embedded_profile)
    key->embedded = f.embedded_profile->id ();
  key->cicp = f.cicp;
  if (f.mosaic ())
    key->sensor
        = sensor_key{ f.cfa,   f.xtrans,        f.black,
                      f.white, f.xyz_to_camera, f.calibration_illuminant,
                      {},      f.iso,           f.fourth };

  // closure order identifies each overlay's exact prefix, including local
  // self-views. the nested source ID fixes its intrinsic decoder facts.
  key->upstream.reserve (closure.order.size ());
  for (const auto &prefix : closure.order)
    {
      const auto &image
          = prefix.revision
                ? *closure.resources.revisions.at (*prefix.revision)
                : *closure.root;
      const auto &needed = closure.inputs.at (prefix);
      auto &part = key->upstream.emplace_back ();
      part.source = image.source;
      part.input = image.input;
      part.working = image.working;
      std::set<instance_id> producers;
      for (auto id : needed.masks)
        {
          const auto &m = image.masks.at (id);
          part.masks.emplace (id, m);
          producers.insert (m.producer);
        }
      std::optional<exposure_facts> facts;
      if (auto it = o.exposure.find (image.source); it != o.exposure.end ())
        facts = it->second;
      else if (image.source == original.source)
        facts = camera_exposure (original);

      for (const auto &item : image.stack)
        {
          const bool bypass
              = !prefix.revision && o.unframed.contains (item.id);
          if (needed.candidates.contains (item.id) && !bypass)
            {
              // a disabled producer can supply a candidate without its blend
              auto &op = part.stack.emplace_back (item.id, item.params,
                                                  item.enabled);
              if (item.enabled)
                {
                  op.coverage = item.coverage;
                  op.opacity = item.opacity;
                  op.mode = item.mode;
                  op.space = item.space;
                  op.blend_ev = item.blend_ev;
                }
              if (auto *e = std::get_if<exposure> (&op.params))
                {
                  if (e->deflicker)
                    {
                      e->ev = 0;
                      e->compensate_bias = e->compensate_highlights = false;
                      if (facts)
                        part.histogram = facts->raw_histogram;
                    }
                  else
                    {
                      e->percentile = e->target = 0;
                      if (facts && e->compensate_bias)
                        part.camera_bias = facts->camera_bias;
                      if (facts && e->compensate_highlights)
                        part.highlight_bias = facts->highlight_bias;
                    }
                }
              if (std::holds_alternative<sigmoid_settings> (op.params))
                key->peak = request.delivery.settings.peak;
              if (auto *local = std::get_if<operation_values> (&op.params);
                  local && operation (local->name).uses_target)
                key->delivery = _target (request.delivery);
              if (auto *c = std::get_if<calibration> (&op.params);
                  c && !c->illuminant && image.source == original.source
                  && key->sensor)
                key->sensor->neutral = f.as_shot_neutral;
            }
          else if (producers.contains (item.id))
            part.stack.push_back ({ item.id, exposure{}, false });
          if (item.id == prefix.through)
            break;
        }
    }
  if (stage != cache_stage::working)
    key->delivery = _target (request.delivery);
  if (stage == cache_stage::display && o.display)
    {
      key->monitor = _target (o.display->monitor);
      if (o.display->proof)
        key->proof = _target (*o.display->proof);
      key->paper = o.display->paper;
    }
  if (stage == cache_stage::encoded)
    {
      key->depth = o.depth;
      if (!floating_point (o.depth))
        key->dithering = o.dithering;
    }
  return cache_key (std::move (key));
}

render_cache::render_cache (memory_budget budget, std::size_t max_entries)
    : budget (std::move (budget)), limit (max_entries)
{
}

render_cache::pin
render_cache::lookup (const cache_key &key)
{
  const auto it = std::ranges::find (recent, key, &entry::key);
  if (it == recent.end ())
    return {};
  recent.splice (recent.begin (), recent, it);
  return recent.front ().image;
}

render_cache::pin
render_cache::find (const cache_key &key)
{
  std::lock_guard lock (mutex);
  return lookup (key);
}

void
render_cache::clear ()
{
  std::lock_guard lock (mutex);
  recent.clear ();
}

bool
render_cache::trim (std::size_t bytes)
{
  if (!limit || bytes > budget.capacity ())
    return false;
  while (recent.size () >= limit
         || budget.capacity () - budget.used () < bytes)
    {
      auto it
          = std::find_if (recent.rbegin (), recent.rend (), [] (const auto &e)
                            { return e.image.use_count () == 1; });
      if (it == recent.rend ())
        return false;
      recent.erase (std::prev (it.base ()));
    }
  return true;
}

bool
render_cache::publish (const cache_key &key, const evaluated_image &result,
                       std::stop_token stop)
{
  check_canceled (stop);
  const auto &k = *key.data;
  if (k.stage != cache_stage::working || k.format != result.pixels.format ()
      || k.region != result.pixels.bounds () || k.grid != result.pixels.grid ()
      || (!k.plane && result.plane) || (!k.detail && result.detail))
    throw std::invalid_argument ("unexpected cache output");
  // an absent requested plane may represent an inactive mask. never retain
  // a partial result in its place.
  if ((k.plane && !result.plane) || (k.detail && k.sensor && !result.detail))
    return false;
  const bool scalar = k.format.role == channel_role::coverage;
  const auto lanes = k.format.channels () + int (!scalar && result.plane)
                     + int (bool (result.detail));
  const auto bytes = std::size_t (k.region.width) * k.region.height * lanes
                     * sizeof (float);
  {
    std::lock_guard lock (mutex);
    if (lookup (key))
      return true;
    if (!trim (bytes))
      return false;
  }

  // copy only the valid rectangle. retaining a crop might pin a much larger
  // allocation and would expose the entry to writes through a caller's alias.
  auto copy = [&] (const image_buffer &image)
    {
      if (image.raw ()->device_dirty () || image.bounds () != k.region
          || image.grid () != k.grid)
        throw std::invalid_argument ("incomplete cache input");
      auto output = budget.allocate (k.region, image.format (), k.grid, stop);
      if (dt_hl_copy_window_cpu (image.raw (), 0, 0, output.raw ()))
        throw std::runtime_error ("cache copy failed");
      return output;
    };
  try
    {
      evaluated_image saved{ copy (result.pixels), {} };
      if (result.plane)
        saved.plane = scalar ? saved.pixels : copy (*result.plane);
      if (result.detail)
        saved.detail = copy (*result.detail);
      auto owned = std::make_shared<const evaluated_image> (std::move (saved));
      std::lock_guard lock (mutex);
      check_canceled (stop);
      if (lookup (key))
        return true;
      if (!trim (0))
        return false;
      recent.push_front ({ key, std::move (owned) });
      return true;
    }
  catch (const std::bad_alloc &)
    {
      // another render may have consumed the available capacity before
      // allocation
      return false;
    }
}

std::optional<evaluated_image>
render_cache::reuse (const cache_key &key, const render_request &request)
{
  auto stored = find (key);
  if (!stored)
    return {};
  const auto &readings = request.options.measurements;
  for (const auto &m : readings)
    if (m.through || m.space != measurement_space::working
        || intersection (stored->pixels.bounds (), m.region) != m.region
        || stored->pixels.format ().model != color_model::rgb)
      return {};

  auto result = *stored;
  for (const auto &m : readings)
    result.observations.push_back (measure (result.pixels, m));
  return result;
}
}
