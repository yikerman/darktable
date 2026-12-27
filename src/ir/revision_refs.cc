/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/revision_refs.h"

#include <algorithm>
#include <stdexcept>

namespace dt
{
namespace
{
struct resolver
{
  const revision_resources &available;
  const std::optional<render_selection> render{};
  const valid_edit *root = nullptr; // a fragment has none
  revision_resources resources{};
  std::map<revision_stage, stage_inputs> inputs{};
  std::vector<revision_stage> order{};
  std::set<revision_stage> visiting{};
  std::vector<revision_id> archived{};

  void
  asset (asset_id id)
  {
    const auto it = available.assets.find (id);
    if (it == available.assets.end () || it->second.id () != id)
      throw std::invalid_argument ("missing or replaced edit asset");
    resources.assets.insert (*it);
  }

  void
  assets (const settings &params)
  {
    for (const auto &[name, field] : params.fields)
      if (const auto *binding = std::get_if<std::optional<asset_id>> (&field);
          binding && *binding)
        asset (**binding);
  }

  const edit &
  bind (std::optional<revision_id> id)
  {
    if (!id)
      return **root;
    const auto it = available.revisions.find (*id);
    if (it == available.revisions.end ())
      throw std::invalid_argument ("missing referenced revision");
    if (resources.revisions.insert (*it).second && !render)
      archived.push_back (*id);
    return *it->second;
  }

  void
  visit (revision_stage stage)
  {
    if (inputs.contains (stage))
      return;
    if (!visiting.insert (stage).second)
      throw std::invalid_argument ("cyclic revision reference");
    if (visiting.size () > 64)
      throw std::length_error ("nested revision limit exceeded");

    const edit &image = bind (stage.revision);
    const auto original = available.originals.find (image.source);
    if (original == available.originals.end ()
        || (original->second && original->second->id () != image.source))
      throw std::invalid_argument ("unbound original");
    if (render && !original->second)
      throw std::invalid_argument ("offline original");
    resources.originals.insert (*original);

    const bool requested
        = !stage.revision && render && stage.through == render->through;
    if (image.color.icc)
      asset (*image.color.icc);
    if (image.output_profile
        && (!render || (requested && render->use_output_profile)))
      asset (*image.output_profile);

    auto end = image.stack.end ();
    if (stage.through)
      {
        end = std::ranges::find (image.stack, *stage.through, &instance::id);
        if (end == image.stack.end ())
          throw std::invalid_argument ("missing requested stage");
        ++end;
      }

    stage_inputs needed;
    std::vector<mask_id> masks;
    if (requested && render->candidate)
      needed.candidates.insert (*render->candidate);
    if (requested && render->plane)
      masks.push_back (*render->plane);
    if (!render && !stage.through)
      for (const auto &[id, part] : image.masks)
        masks.push_back (id);
    for (auto item = image.stack.begin (); item != end; ++item)
      if (item->enabled || !render)
        {
          needed.candidates.insert (item->id);
          if (item->coverage && item->blend_enabled)
            masks.push_back (*item->coverage);
        }

    while (!masks.empty ())
      {
        const auto id = masks.back ();
        masks.pop_back ();
        if (!needed.masks.insert (id).second)
          continue;
        const auto it = image.masks.find (id);
        if (it == image.masks.end ())
          throw std::invalid_argument ("missing requested mask");
        const mask &part = it->second;
        if (requested && id == render->plane
            && std::ranges::find (image.stack.begin (), end, part.producer,
                                  &instance::id)
                   == end)
          throw std::invalid_argument ("mask after requested stage");
        if (render && !part.enabled)
          continue;
        if (const auto *group = std::get_if<mask_group> (&part.value))
          for (const auto &member : group->members)
            if (member.enabled || !render)
              masks.push_back (member.child);
        if (const auto *p = std::get_if<asset_id> (&part.value))
          asset (*p);
        if (part.reads (guide::candidate))
          needed.candidates.insert (part.producer);
      }

    for (auto item = image.stack.begin (); item != end; ++item)
      {
        if (!needed.candidates.contains (item->id))
          continue;
        if (const auto *layer = layer_of (item->params))
          visit ({ layer->revision ? layer->revision : stage.revision,
                   layer->through });
        assets (item->params);
      }

    visiting.erase (stage);
    inputs.emplace (stage, std::move (needed));
    order.push_back (stage);
  }

  // a requested prefix can terminate a self-reference, but the complete
  // referenced document still owns its later and disabled settings
  void
  complete ()
  {
    for (std::size_t i = 0; i < archived.size (); ++i)
      visit ({ archived[i], {} });
  }

  revision_closure
  closure () &&
  {
    return { *root, std::move (resources), std::move (inputs),
             std::move (order) };
  }
};
}

revision_closure
resolve_authored (const valid_edit &root, const revision_resources &available)
{
  resolver walk{ .available = available, .root = &root };
  walk.visit ({});
  walk.complete ();
  return std::move (walk).closure ();
}

revision_resources
resolve_fragment (const valid_fragment &parts,
                  const revision_resources &available)
{
  resolver walk{ .available = available };
  for (const auto &[id, part] : parts->masks)
    if (const auto *raster = std::get_if<asset_id> (&part.value))
      walk.asset (*raster);
  for (const auto &item : parts->stack)
    {
      if (const auto *layer = layer_of (item.params); layer && layer->revision)
        walk.visit ({ layer->revision, layer->through });
      walk.assets (item.params);
    }
  walk.complete ();
  return std::move (walk.resources);
}

revision_resources
resolve_preset (const partial_settings &preset,
                const revision_resources &available)
{
  resolver walk{ .available = available };
  for (const auto &key : preset.keys)
    {
      const auto &value = preset.values.fields.at (key);
      if (const auto *asset = std::get_if<std::optional<asset_id>> (&value);
          asset && *asset)
        walk.asset (**asset);
      if (const auto *layer = std::get_if<layer_source> (&value))
        {
          if (!layer->revision)
            throw std::invalid_argument (
                "a preset cannot refer to an instance of the source photo");
          walk.visit ({ layer->revision, layer->through });
        }
    }
  if (preset.blend)
    for (const auto &[id, part] : preset.blend->masks)
      if (const auto *raster = std::get_if<asset_id> (&part.value))
        walk.asset (*raster);
  walk.complete ();
  return std::move (walk.resources);
}

revision_closure
resolve_render (const valid_edit &root, const revision_resources &available,
                render_selection selection)
{
  resolver walk{ .available = available, .render = selection, .root = &root };
  walk.visit ({ {}, selection.through });
  return std::move (walk).closure ();
}
}
