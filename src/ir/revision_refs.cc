/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/revision_refs.h"
#include "ir/edit_order.h"

#include <algorithm>
#include <stdexcept>

namespace dt
{
namespace
{
struct resolver
{
  const revision_resources &available;
  const std::optional<render_selection> render;
  revision_closure result;
  std::set<revision_stage> visiting;
  std::vector<revision_id> archived;

  void
  asset (asset_id id)
  {
    const auto it = available.assets.find (id);
    if (it == available.assets.end () || it->second.id () != id)
      throw std::invalid_argument ("missing or replaced edit asset");
    result.resources.assets.insert (*it);
  }

  const edit &
  bind (std::optional<revision_id> id)
  {
    if (!id)
      {
        if (!result.root)
          throw std::invalid_argument ("missing root edit");
        return *result.root;
      }
    const auto it = available.revisions.find (*id);
    if (it == available.revisions.end () || !it->second)
      throw std::invalid_argument ("missing referenced revision");
    if (result.resources.revisions.insert (*it).second && !render)
      archived.push_back (*id);
    return *it->second;
  }

  void
  visit (revision_stage stage)
  {
    if (result.inputs.contains (stage))
      return;
    if (!visiting.insert (stage).second)
      throw std::invalid_argument ("cyclic revision reference");
    if (visiting.size () > 64)
      throw std::length_error ("nested revision limit exceeded");

    const edit &image = bind (stage.revision);
    if (validate_order (image) != order_error::none)
      throw std::invalid_argument ("invalid edit order");
    const auto original = available.originals.find (image.source);
    if (original == available.originals.end ()
        || (original->second && original->second->id () != image.source))
      throw std::invalid_argument ("unbound original");
    if (render && !original->second)
      throw std::invalid_argument ("offline original");
    result.resources.originals.insert (*original);

    const bool requested
        = !stage.revision && render && stage.through == render->through;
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
    if (requested && render->plane)
      masks.push_back (*render->plane);
    if (!render && !stage.through)
      for (const auto &[id, part] : image.masks)
        masks.push_back (id);
    for (auto item = image.stack.begin (); item != end; ++item)
      if (item->enabled || !render)
        {
          needed.candidates.insert (item->id);
          if (item->coverage)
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
          for (const auto &member : *group)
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
        if (const auto *layer = std::get_if<overlay> (&item->params))
          visit ({ layer->revision ? layer->revision : stage.revision,
                   layer->through });
        if (const auto *local = std::get_if<operation_values> (&item->params))
          for (const auto &[name, field] : local->fields)
            if (const auto *binding
                = std::get_if<std::optional<asset_id>> (&field);
                binding && *binding)
              asset (**binding);
      }

    visiting.erase (stage);
    result.inputs.emplace (stage, std::move (needed));
    result.order.push_back (stage);
  }
};
}

revision_closure
resolve_authored (std::shared_ptr<const edit> root,
                  const revision_resources &available)
{
  resolver walk{ available, {}, { std::move (root), {}, {}, {} }, {}, {} };
  walk.visit ({});
  // a requested prefix can terminate a self-reference, but the complete
  // referenced document still owns its later and disabled settings
  for (std::size_t i = 0; i < walk.archived.size (); ++i)
    walk.visit ({ walk.archived[i], {} });
  return std::move (walk.result);
}

revision_closure
resolve_render (std::shared_ptr<const edit> root,
                const revision_resources &available,
                render_selection selection)
{
  resolver walk{
    available, selection, { std::move (root), {}, {}, {} }, {}, {}
  };
  walk.visit ({ {}, selection.through });
  return std::move (walk.result);
}
}
