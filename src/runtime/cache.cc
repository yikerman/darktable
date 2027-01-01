/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/cache.h"
#include "core/variables.h"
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
  input_traits input;
  input_color color;
  dt_colorspaces_color_profile_type_t working;
  std::vector<instance> stack;
  std::size_t camera_steps = 0;
  bool monochrome = false;
  std::map<mask_id, mask> masks;
  std::map<instance_id, revision_stage> layers;
  bool operator== (const branch &) const = default;
};
}

struct cache_key::inputs
{
  cache_stage stage;
  backend target;
  std::uint64_t algorithm;
  render_quality quality;
  input_facts facts;
  pixel_rect decoded_bounds, region;
  sample_grid decoded_grid;
  sample_format decoded_format;
  sample_format format;
  sample_grid grid;
  interpolation_filters filters;
  std::optional<mask_id> plane;
  std::optional<instance_id> uncropped;
  bool all_masks, resize_early;
  std::optional<operation_view> view;
  std::optional<output_variables> variables;
  std::set<instance_id> readings;
  std::optional<pixel_rect> guide_window;
  bool before_scan = false;
  std::optional<channel_view> channel;
  bool show_mask = false, false_color = false;
  float mask_mix = 0;
  bool detail;
  std::vector<branch> upstream;
  std::optional<target_key> delivery, proof, monitor;
  window_encoding tones = window_encoding::monitor;
  bool paper = false;
  std::optional<render_purpose> purpose{};
  std::optional<instance_id> first_effect{};
  bool output = false;
  std::optional<gamut_warning> gamut{};
  std::optional<raw_warning> raw{};
  bool scope = false;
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
  if (!matches (*closure.root, original))
    throw std::invalid_argument ("cache input does not match edit");

  auto key = std::make_shared<cache_key::inputs> ();
  key->stage = stage;
  key->target = target;
  key->algorithm = algorithm;
  key->quality = o.quality;
  key->facts = f;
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
  key->filters = o.filters;
  key->format = o.format;
  if (stage == cache_stage::working
      && (o.format.model == color_model::cmyk
          || o.format.model == color_model::xyz))
    key->format = { color_model::rgb, channel_role::alpha };
  key->plane = o.plane;
  key->uncropped = o.uncropped;
  key->all_masks = o.all_masks;
  key->resize_early = o.resize_early;
  key->view = o.view;
  key->show_mask = o.mask_view ();
  if (o.purpose == render_purpose::preview
      && o.quality == render_quality::full)
    key->readings = o.readings;
  key->channel = o.channel;
  key->detail = o.detail;

  // closure order identifies each overlay's exact prefix, including local
  // self-views. the nested source ID fixes its intrinsic decoder facts.
  key->upstream.reserve (closure.order.size ());
  for (const auto &prefix : closure.order)
    {
      const auto &bound
          = prefix.revision ? closure.resources.revisions.at (*prefix.revision)
                            : closure.root;
      const auto &image = *bound;
      const auto ops = bound.operations ();
      const auto start = bound.working_start ();
      const bool deferred = start > first_rgb (image);
      const auto &needed = closure.inputs.at (prefix);
      auto &part = key->upstream.emplace_back ();
      part.layers = needed.layers;
      part.source = image.source;
      part.input = image.input;
      // passthrough changes the hot-pixel neighborhood even in a prefix
      // that ends before the demosaicer
      part.monochrome = monochrome_sensor (bound);
      part.color = image.color;
      part.working = image.working;
      std::set<instance_id> producers;
      for (auto id : needed.masks)
        {
          const auto &m = image.masks.at (id);
          part.masks.emplace (id, m);
          producers.insert (m.producer);
        }
      const bool root = prefix == closure.order.back ();
      const auto first = root ? output_start (image, o) : image.stack.size ();
      for (std::size_t i = 0; i < image.stack.size (); ++i)
        {
          const auto &item = image.stack[i];
          const bool bypass
              = !prefix.revision && o.unframed.contains (item.id);
          const bool candidate
              = needed.candidates.contains (item.id) && !bypass;
          const auto &binding = ops[i];
          const bool observed
              = producers.contains (item.id)
                || (root && o.channel && o.channel->id == item.id);
          if (root && binding.spec->output_effect && (candidate || observed))
            {
              key->purpose = o.purpose;
              key->depth = o.depth;
              if (i >= first && !key->first_effect)
                {
                  // a skipped edit can still move the resize boundary
                  // between two retained effects in a diagnostic
                  key->output = !(o.view && o.view->monitor_codes);
                  if (key->output
                      || o.grid != sample_grid{ key->decoded_grid.scale })
                    key->first_effect = item.id;
                  if (key->output)
                    key->delivery = _target (request.delivery);
                }
            }
          if (candidate)
            {
              // a disabled producer can supply a candidate without its blend
              auto &op = part.stack.emplace_back (
                  item.id, item.params,
                  item.enabled
                      && !prefix.excluded.contains (item.params.name));
              if (op.enabled && item.blend_enabled)
                {
                  if (needed.suppress_mask != item.id)
                    op.coverage = item.coverage;
                  op.opacity = item.opacity;
                  op.mode = item.mode;
                  op.blend_ev = item.blend_ev;
                }
              if (root && binding.spec->uses_variables && o.variables)
                key->variables = *o.variables;
              if (binding.spec->uses_target)
                key->delivery = _target (request.delivery);
              if (binding.spec->purpose_variant
                  && binding.spec->purpose_variant (binding.settings,
                                                    o.purpose))
                key->purpose = o.purpose;
            }
          else if (observed)
            {
              // an input probe needs its position and color space even
              // when the operation and its settings are bypassed
              part.stack.push_back ({ item.id, {}, false });
              if (deferred && i < start && bound.needs_working (i))
                part.stack.back ().params.name = item.params.name;
            }
          // deferring the camera profile can change a mask inside this prefix
          if (deferred && i < start)
            part.camera_steps = part.stack.size ();
          if (item.id == prefix.through)
            break;
        }
    }
  if (stage != cache_stage::working)
    key->delivery = _target (request.delivery);
  if (stage == cache_stage::display && o.display)
    {
      key->gamut = o.gamut;
      key->raw = o.raw;
      key->scope = o.scope;
      key->monitor = _target (o.display->monitor);
      if (o.show_mask || o.channel || (o.view && o.view->monitor_codes)
          || o.gamut || (o.raw && o.raw->mode != 2))
        key->tones = o.display->tones;
      key->show_mask = o.show_mask;
      if (o.show_mask && !o.channel)
        key->mask_mix = o.mask_mix;
      if (o.channel)
        key->false_color = o.false_color;
      if (o.display->proof)
        key->proof = _target (*o.display->proof);
      key->paper = o.display->paper;
    }
  if (stage == cache_stage::working && key->output && request.warns_output ())
    key->gamut = gamut_warning{ 0, o.gamut->lower, o.gamut->upper };
  if (stage == cache_stage::encoded)
    {
      key->depth = o.depth;
      if (!floating_point (o.depth))
        key->dithering = o.dithering;
    }
  return cache_key (std::move (key));
}

cache_key
cache_key::guide (const operation_context &context,
                  const operation_values &settings) const
{
  const auto id = context.instance;
  auto key = std::make_shared<inputs> (*data);
  key->guide_window = context.window;
  // the same guide window can have a different upstream rounding policy
  key->before_scan = context.frame.before_scan;
  key->readings.clear ();
  auto &stack = key->upstream.back ().stack;
  auto it = std::ranges::find (stack, id, &instance::id);
  stack.erase (it + 1, stack.end ());
  *it = { id, settings };
  if (key->view && key->view->id == id)
    key->view.reset ();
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

static image_buffer
_snapshot (const memory_budget &budget, const image_buffer &image,
           std::stop_token stop)
{
  auto output = budget.allocate (image.bounds (), image.format (),
                                 image.grid (), stop);
  if (dt_hl_copy_window_cpu (image.raw (), 0, 0, output.raw ()))
    throw std::runtime_error ("cache copy failed");
  return output;
}

bool
render_cache::insert (entry saved, std::stop_token stop)
{
  std::lock_guard lock (mutex);
  check_canceled (stop);
  if (lookup (saved.key))
    return true;
  if (!trim (0))
    return false;
  recent.push_front (std::move (saved));
  return true;
}

bool
render_cache::publish (const cache_key &key, const evaluated_image &result,
                       std::stop_token stop)
{
  check_canceled (stop);
  const auto &k = *key.data;
  const bool scalar = k.format.role == channel_role::coverage;
  const bool plane = k.plane || (k.view && k.show_mask);
  if (k.stage != cache_stage::working || k.format != result.pixels.format ()
      || (k.output && !scalar) != bool (result.output)
      || (result.output && k.delivery != _target (*result.output))
      || k.region != result.pixels.bounds () || k.grid != result.pixels.grid ()
      || bool (k.channel) != bool (result.channel)
      || (!scalar && bool (k.gamut)) != bool (result.gamut)
      || (!k.all_masks && !result.masks.empty ()) || (!plane && result.plane)
      || (!k.detail && result.detail))
    throw std::invalid_argument ("unexpected cache output");
  // an absent requested plane may represent an inactive mask. never retain
  // a partial result in its place.
  if ((plane && !result.plane)
      || (k.detail && k.facts.raw () && !result.detail))
    return false;
  const auto lanes = result.masks.size () + k.format.channels ()
                     + int (!scalar && result.plane)
                     + int (bool (result.detail)) + int (bool (result.channel))
                     + int (bool (result.gamut));
  auto bytes = std::size_t (k.region.width) * k.region.height * lanes
               * sizeof (float);
  for (const auto &[id, report] : result.readings)
    if (report.is<scope_counts> ())
      bytes += report.as<scope_counts> ().values ().size_bytes ();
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
      return _snapshot (budget, image, stop);
    };
  try
    {
      evaluated_image saved{ copy (result.pixels), {} };
      saved.output = result.output;
      saved.readings = result.readings;
      for (auto &[id, report] : saved.readings)
        if (report.is<scope_counts> ())
          {
            const auto &source = report.as<scope_counts> ();
            const auto data = source.values ();
            auto held = budget.reserve (data.size_bytes (), stop);
            auto table = std::make_shared_for_overwrite<std::uint32_t[]> (
                data.size ());
            std::ranges::copy (data, table.get ());
            scope_counts counts{ source.columns, std::move (table) };
            counts.hold (std::move (held));
            report = typed_settings (std::move (counts));
          }
      for (const auto &[id, mask] : result.masks)
        saved.masks.emplace (id, copy (mask));
      if (result.plane)
        saved.plane = scalar ? saved.pixels : copy (*result.plane);
      if (result.channel)
        saved.channel = copy (*result.channel);
      if (result.gamut)
        saved.gamut = copy (*result.gamut);
      if (result.detail)
        saved.detail = copy (*result.detail);
      auto owned = std::make_shared<const evaluated_image> (std::move (saved));
      return insert ({ key, std::move (owned) }, stop);
    }
  catch (const std::bad_alloc &)
    {
      // another render may have consumed the available capacity before
      // allocation
      return false;
    }
}

operation_guide
render_cache::guides::operator() (
    device_chain &chain, const operation_context &context,
    const operation_values &settings, bool retain,
    const std::function<image_buffer ()> &compute)
{
  const auto id = context.instance;
  const pixel_rect window = context.window;
  const bool same_device = chain.target () == frame.data->target;
  const auto saved
      = [&] (image_buffer pixels, const pin &entry) -> operation_guide
    {
      if (!retain)
        return { pixels };
      auto plane = std::shared_ptr<const image_buffer> (entry, &entry->pixels);
      complete.emplace (id, plane);
      return { pixels, std::move (plane) };
    };
  // a complete-input report precedes the individual tiles, even on a miss
  if (same_device)
    if (const auto it = complete.find (id); it != complete.end ())
      return { it->second->crop (window), it->second };

  const auto key = frame.guide (context, settings);
  if (same_device)
    if (auto hit = cache.find (key))
      return saved (hit->pixels, hit);

  auto pixels = compute ();
  const auto bytes
      = std::size_t (window.width) * window.height * sizeof (float);
  bool room = false;
  if (same_device && pending.size () < cache.limit)
    {
      std::lock_guard lock (cache.mutex);
      room = cache.trim (bytes);
    }
  if (!room && !retain)
    return { pixels };
  chain.read_host (pixels);
  if (room)
    try
      {
        auto copy = std::make_shared<const evaluated_image> (
            evaluated_image{ _snapshot (cache.budget, pixels, stop), {} });
        pending.push_back ({ key, copy });
        return saved (pixels, copy);
      }
    catch (const std::bad_alloc &)
      {
        if (!retain)
          return { pixels };
      }
  // a live reading must work without cache capacity. never let a cached
  // frame keep its claim on the working pool
  cacheable = false;
  auto plane
      = std::make_shared<const image_buffer> (_snapshot (work, pixels, stop));
  if (same_device)
    complete.emplace (id, plane);
  return { pixels, std::move (plane) };
}

void
render_cache::guides::publish ()
{
  for (auto &saved : pending)
    cache.insert (std::move (saved), stop);
}

std::optional<evaluated_image>
render_cache::reuse (const cache_key &key, const render_request &request)
{
  auto stored = find (key);
  if (!stored)
    return {};
  const auto &readings = request.options.measurements;
  // scope tables must be charged to the working pool, and filtered picks
  // can need samples outside the cached rectangle
  for (const auto &m : readings)
    if (stored->output || m.through || m.kind != measurement_kind::picker
        || m.denoise || m.space != measurement_space::working
        || intersection (stored->pixels.bounds (), m.region) != m.region
        || stored->pixels.format ().model != color_model::rgb)
      return {};

  auto result = *stored;
  if (result.output)
    result.output = request.delivery;
  for (const auto &m : readings)
    result.observations.push_back (
        on_host ([&] (device_chain &chain)
                   { return measure (chain, result.pixels, m); }));
  return result;
}
}
