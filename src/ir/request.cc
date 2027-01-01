/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/request.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
decode_binding::decode_binding (const edit &image) : source (image.source)
{
  if (image.input.kind != input_kind::rgb)
    return;
  working = image.working;
  profile = image.color.profile;
  icc = image.color.icc;
}

decode_binding::decode_binding (const decoded_image &original)
    : source (original.source)
{
  const auto &facts = original.facts;
  if (facts.raw ())
    return;
  working = facts.working;
  profile = facts.assigned.type;
  if (facts.assigned.icc)
    icc = facts.assigned.icc->id ();
}

bool
supports_input (const edit &image, const input_facts &facts)
{
  const auto profile = image.color.profile;
  if (facts.raw () && profile != DT_COLORSPACE_NONE
      && profile != DT_COLORSPACE_FILE && !builtin_input (profile))
    {
      if (profile == DT_COLORSPACE_DNG_LOOK)
        {
          if (!facts.dng || !facts.dng->profile)
            return false;
        }
      else if (profile == DT_COLORSPACE_STANDARD_MATRIX)
        {
          if (!(facts.dng ? facts.dng->standard : facts.xyz_to_camera))
            return false;
        }
      else if (!facts.matrices.contains (profile))
        return false;
    }
  // older edits can predate recognition of the as-shot light in a file
  const auto available = facts.traits ();
  return available.kind == image.input.kind
         && available.color >= image.input.color
         && facts.quality == decode_quality::full;
}

bool
matches (const edit &image, const decoded_image &original)
{
  return supports_input (image, original.facts)
         && decode_binding (image) == decode_binding (original);
}

const pinned_source &
render_request::original () const
{
  return *closure.resources.originals.at (closure.root->source);
}

void
unframe (render_options &options, const edit &image, instance_id from)
{
  const auto first = std::ranges::find (image.stack, from, &instance::id);
  for (const auto &item : std::ranges::subrange (first, image.stack.end ()))
    if (operation (item.params.name).reframes ())
      options.unframed.insert (item.id);
}

request_ptr
capture_request (const valid_edit &root, const revision_resources &available,
                 render_options options,
                 std::optional<bound_target> replacement)
{
  options.region.validate ();
  options.grid.validate ();
  if (options.filters.warp < pixel_filter::bilinear
      || options.filters.warp > pixel_filter::lanczos2
      || options.filters.scaling < pixel_filter::bilinear
      || options.filters.scaling > pixel_filter::lanczos3)
    throw std::invalid_argument ("invalid pixel interpolator");
  options.format.channels ();
  if (options.purpose == render_purpose::export_file
      && (options.display || !options.unframed.empty () || options.view))
    throw std::invalid_argument ("view-only options on an export");
  if (options.resize_early
      && (options.purpose != render_purpose::export_file
          || options.grid.scale >= 1))
    throw std::invalid_argument ("early resizing requires a reduced export");
  if (options.all_masks
      && (options.purpose != render_purpose::export_file || options.plane))
    throw std::invalid_argument ("invalid mask layer selection");
  if (options.display && options.display->monitor.model != color_model::rgb)
    throw std::invalid_argument ("display requires RGB");

  if (options.scope && !options.display)
    throw std::invalid_argument ("scope requires a display");
  if ((options.gamut || options.raw)
      && (options.purpose != render_purpose::preview || !options.display))
    throw std::invalid_argument ("inspection requires a preview display");
  if (const auto &g = options.gamut;
      g
      && !(g->colorscheme >= 0 && g->colorscheme <= 2 && g->lower >= -32
           && g->lower <= -4 && g->upper >= 0 && g->upper <= 100))
    throw std::invalid_argument ("invalid gamut warning");
  if (const auto &r = options.raw;
      r
      && !(r->mode >= 0 && r->mode <= 2 && r->colorscheme >= 0
           && r->colorscheme <= 3 && r->threshold >= 0 && r->threshold <= 2))
    throw std::invalid_argument ("invalid raw warning");

  if ((options.show_mask || options.channel)
      && (options.purpose != render_purpose::preview || !options.display
          || (options.view && (options.channel || options.plane))
          || (options.show_mask && !options.plane && !options.view)
          || !(options.mask_mix >= 0 && options.mask_mix <= 1)))
    throw std::invalid_argument ("invalid mask preview");
  render_selection selection{ options.through, options.plane, !replacement };
  // mask coverage and device values both follow later geometry alone
  if (options.view && (options.show_mask || options.view->monitor_codes))
    selection.mask_view = options.view->id;
  if (const auto &channel = options.channel)
    {
      const auto *item = find_instance (*root, channel->id);
      const auto *spec = item ? &operation (item->params.name) : nullptr;
      if (!spec || spec->formats (root->input.kind).reads != picture::rgb
          || !spec->preserves_frame ()
          || (channel->from != guide::candidate
              && channel->from != guide::input)
          || channel->component < mask_channel::gray
          || channel->component > mask_channel::lab_hue)
        throw std::invalid_argument ("invalid mask channel");
      if (channel->from == guide::candidate)
        selection.candidate = channel->id;
    }
  if (const auto id = options.suppress_mask)
    {
      const auto *item = find_instance (*root, *id);
      if (options.purpose != render_purpose::preview || !options.display
          || options.display->proof || !item || !item->enabled
          || !item->blend_enabled || !item->has_blend ())
        throw std::invalid_argument ("invalid mask comparison");
      selection.suppress_mask = id;
    }
  auto closure = resolve_render (root, available, selection);
  const edit &image = *closure.root;
  const auto &stack = image.stack;
  auto end = stack.end ();
  if (options.through)
    end = std::ranges::find (stack, *options.through, &instance::id) + 1;
  if (options.channel
      && std::ranges::find (stack.begin (), end, options.channel->id,
                            &instance::id)
             == end)
    throw std::invalid_argument ("channel outside requested stages");
  if (options.suppress_mask
      && std::ranges::find (stack.begin (), end, *options.suppress_mask,
                            &instance::id)
             == end)
    throw std::invalid_argument ("mask comparison outside requested stages");
  for (const auto id : options.unframed)
    {
      const auto item = std::ranges::find (stack, id, &instance::id);
      if (item == stack.end () || !operation (item->params.name).reframes ())
        throw std::invalid_argument ("missing geometry stage");
    }
  if (options.uncropped)
    {
      const auto item = std::ranges::find (stack.begin (), end,
                                           *options.uncropped, &instance::id);
      if (options.purpose != render_purpose::preview
          || (options.display && options.display->proof) || item == end
          || !item->enabled || options.unframed.contains (item->id)
          || !operation (item->params.name).reframes ())
        throw std::invalid_argument ("invalid crop preview");
    }
  std::optional<typed_settings> view;
  if (options.view)
    {
      const auto item = std::ranges::find (stack.begin (), end,
                                           options.view->id, &instance::id);
      const auto *spec = item == end || !item->enabled
                             ? nullptr
                             : &operation (item->params.name);
      const float scale = options.view->mask_scale;
      if (spec && spec->view
          && (spec->view_kind == view_result::mask) == options.show_mask
          && (options.show_mask ? !options.view->monitor_codes && scale > 0
                                      && std::isfinite (scale)
                                : scale == 1))
        view = spec->view->parse (options.view->fields);
      if (!view)
        throw std::invalid_argument ("missing or invalid operation view");
    }
  for (const auto &m : options.measurements)
    {
      if (m.grid == measurement_grid::preview
          && (!m.through || options.purpose != render_purpose::preview
              || m.kind != measurement_kind::picker))
        throw std::invalid_argument ("invalid preview measurement");
      if (m.space == measurement_space::lch
          && m.kind != measurement_kind::picker)
        throw std::invalid_argument ("LCh measurement requires a picker");
      if (m.denoise
          && (m.kind != measurement_kind::picker
              || m.space != measurement_space::working))
        throw std::invalid_argument (
            "denoising requires a working RGB picker");
      if (m.kind == measurement_kind::range)
        {
          if (!m.before || m.space != measurement_space::working
              || m.range < rgb_range_source::all
              || m.range > rgb_range_source::blue)
            throw std::invalid_argument ("invalid working range measurement");
          if (m.region != pixel_rect{})
            m.region.validate ();
        }
      else
        m.region.validate ();
      if (m.before && !m.through)
        throw std::invalid_argument ("missing measurement stage");
      if (m.through
          && std::ranges::find (stack.begin (), end, *m.through, &instance::id)
                 == end)
        throw std::invalid_argument ("measurement outside requested stages");
      if (m.space == measurement_space::proof
          && !(options.display && options.display->proof))
        throw std::invalid_argument (
            "proof measurement without a proof target");
    }

  std::optional<pinned_asset> profile;
  if (!replacement && image.output_profile)
    profile = closure.resources.assets.at (*image.output_profile);
  auto target = bind_delivery (image.output, std::move (profile), replacement);
  return std::make_shared<const render_request> (
      std::move (closure), std::move (target), std::move (options),
      std::move (view));
}
}
