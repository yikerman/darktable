/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_order.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace dt
{
static bool
_valid (const mask &m)
{
  const auto unit = [] (float x) { return x >= 0 && x <= 1; };
  const auto finite = [] (float x) { return std::isfinite (x); };
  const auto &r = m.refine;
  if (!unit (m.opacity)
      || !(r.feather >= 0 && r.feather <= 1000 && r.blur >= 0
           && r.blur <= 1000)
      || !unit (std::abs (r.contrast)) || !unit (std::abs (r.brightness))
      || !unit (std::abs (r.details)) || m.name.size () > 1024
      || m.name.find ('\0') != std::string::npos)
    return false;
  if (const auto shape = drawing (m))
    return valid_shape (*shape);
  if (auto *p = std::get_if<parametric> (&m.value))
    return p->component >= mask_channel::gray
           && p->component <= mask_channel::lab_hue
           && std::ranges::is_sorted (p->limits)
           && std::ranges::all_of (p->limits, finite);
  if (auto *group = std::get_if<mask_group> (&m.value))
    return std::ranges::all_of (
        *group,
        [&] (const mask_member &child)
          {
            return unit (child.opacity)
                   && child.combine >= DT_MASKS_COMBINE_REPLACE
                   && child.combine <= DT_MASKS_COMBINE_SCREEN;
          });
  if (auto *v = std::get_if<float> (&m.value))
    return unit (*v);
  if (auto *t = std::get_if<threshold> (&m.value))
    return finite (t->minimum);
  return true;
}

order_error
validate_order (const edit &image, std::vector<mask_id> *children_first)
{
  std::map<instance_id, std::size_t> position;
  bool mosaic = image.input != input_kind::rgb;
  std::size_t rgb_start = 0;
  for (std::size_t i = 0; i < image.stack.size (); ++i)
    {
      const instance &item = image.stack[i];
      if (!position.emplace (item.id, i).second)
        return order_error::duplicate_instance;
      if (!(item.opacity >= 0 && item.opacity <= 1
            && std::abs (item.blend_ev) <= 18)
          || !supports_blend (item.space, item.mode))
        return order_error::invalid_range;
      if (mosaic
          && (item.coverage || item.opacity != 1
              || item.mode != DEVELOP_BLEND_NORMAL2))
        return order_error::wrong_stage;
      if (auto *local = std::get_if<operation_values> (&item.params))
        {
          const auto &spec = operation (local->name);
          if (!valid_operation (*local)
              || mosaic != (spec.model == color_model::none))
            return order_error::wrong_stage;
          if ((spec.geometry || mosaic)
              && (item.coverage || item.opacity != 1
                  || item.mode != DEVELOP_BLEND_NORMAL2))
            return order_error::wrong_stage;
        }
      else if (std::holds_alternative<raw_prepare> (item.params))
        {
          if (!mosaic || i != 0)
            return order_error::wrong_stage;
        }
      else if (std::holds_alternative<white_balance> (item.params))
        {
          // white balance can also work on RGB originals, see
          // src/iop/temperature.c:299-304
          if (image.input == input_kind::monochrome
              || (!mosaic && image.input != input_kind::rgb))
            return order_error::wrong_stage;
        }
      else if (const auto *d = std::get_if<demosaic> (&item.params))
        {
          if (!mosaic || !item.enabled || !d->valid (image.input))
            return order_error::wrong_stage;
          mosaic = false;
          rgb_start = i;
        }
      else if (mosaic)
        return order_error::wrong_stage;

      if (const auto *layer = std::get_if<overlay> (&item.params);
          layer && !layer->revision)
        {
          if (!layer->through || !position.contains (*layer->through))
            return order_error::invalid_overlay;
          const auto stage = position.at (*layer->through);
          if (stage < rgb_start || stage >= i)
            return order_error::invalid_overlay;
        }
    }
  if (mosaic)
    return order_error::wrong_stage;

  // producer order is independent of enablement. even a bypassed blend may
  // have a demanded side output, and disabled settings must still round-trip
  std::map<mask_id, std::size_t> users;
  for (const auto &[id, part] : image.masks)
    {
      if (!position.contains (part.producer))
        return order_error::missing_instance;
      if (!_valid (part))
        return order_error::invalid_range;
      const auto i = position.at (part.producer);
      if (i < rgb_start
          || (image.input != input_kind::rgb && i == rgb_start
              && part.reads (guide::input)))
        return order_error::wrong_stage;
      users.emplace (id, 0);
    }
  const auto reference = [&] (mask_id id, instance_id reader)
    {
      auto it = image.masks.find (id);
      if (it == image.masks.end ())
        return order_error::missing_mask;
      if (position.at (it->second.producer) > position.at (reader))
        return order_error::forward_mask;
      return order_error::none;
    };
  for (const instance &item : image.stack)
    if (item.coverage)
      if (auto error = reference (*item.coverage, item.id);
          error != order_error::none)
        return error;

  for (const auto &[id, part] : image.masks)
    if (const auto *group = std::get_if<mask_group> (&part.value))
      for (const auto &member : *group)
        {
          if (auto error = reference (member.child, part.producer);
              error != order_error::none)
            return error;
          ++users.at (member.child);
        }

  // peel groups from the outside in, including detached forms. this avoids
  // recursion on an untrusted document and visits each shared subtree once
  std::vector<mask_id> ready;
  for (auto [id, count] : users)
    if (!count)
      ready.push_back (id);
  for (std::size_t i = 0; i < ready.size (); ++i)
    if (const auto *group
        = std::get_if<mask_group> (&image.masks.at (ready[i]).value))
      for (const auto &member : *group)
        if (--users.at (member.child) == 0)
          ready.push_back (member.child);
  if (ready.size () != users.size ())
    return order_error::cyclic_mask;
  if (children_first)
    children_first->assign (ready.rbegin (), ready.rend ());
  return order_error::none;
}

static order_error
_accept (edit &image, edit &&next)
{
  const auto error = validate_order (next);
  if (error == order_error::none)
    image = std::move (next);
  return error;
}

order_error
insert_instance (edit &image, instance item, std::optional<instance_id> before,
                 std::map<mask_id, mask> produced)
{
  edit next = image;
  const auto to = before
                      ? std::ranges::find (next.stack, *before, &instance::id)
                      : next.stack.end ();
  if (before && to == next.stack.end ())
    return order_error::missing_instance;
  next.stack.insert (to, std::move (item));
  next.masks.merge (produced);
  if (!produced.empty ())
    return order_error::duplicate_mask;
  return _accept (image, std::move (next));
}

order_error
remove_instance (edit &image, instance_id id)
{
  edit next = image;
  const auto it = std::ranges::find (next.stack, id, &instance::id);
  if (it == next.stack.end ())
    return order_error::missing_instance;
  next.stack.erase (it);
  std::erase_if (next.masks, [id] (const auto &entry)
                   { return entry.second.producer == id; });
  return _accept (image, std::move (next));
}

order_error
move_instance (edit &image, instance_id id, std::optional<instance_id> before)
{
  edit next = image;
  const auto from = std::ranges::find (next.stack, id, &instance::id);
  const auto to = before
                      ? std::ranges::find (next.stack, *before, &instance::id)
                      : next.stack.end ();
  if (from == next.stack.end () || (before && to == next.stack.end ()))
    return order_error::missing_instance;
  if (from < to)
    std::rotate (from, from + 1, to);
  if (from > to)
    std::rotate (to, from, from + 1);
  return _accept (image, std::move (next));
}

template <typename Id>
static bool
_reserve (std::map<Id, Id> &ids, Id original, Id start)
{
  if (!std::in_range<std::int64_t> (ids.size ()))
    return false;
  const auto offset = static_cast<std::int64_t> (ids.size ());
  if (start.value > std::numeric_limits<std::int64_t>::max () - offset)
    return false;
  ids.emplace (original, Id{ start.value + offset });
  return true;
}

static order_error
_copy (edit &image, const edit &source, std::vector<instance> copies,
       std::size_t position, instance_id first_new, mask_id first_new_mask)
{
  std::map<instance_id, instance_id> instances;
  std::map<mask_id, mask_id> masks;
  for (auto &item : copies)
    {
      if (!_reserve (instances, item.id, first_new))
        return order_error::invalid_range;
      item.id = instances.at (item.id);
    }
  for (const auto &[id, part] : source.masks)
    if (instances.contains (part.producer)
        && !_reserve (masks, id, first_new_mask))
      return order_error::invalid_range;

  // only local references into the copied range change. shared upstream
  // masks and other revisions retain their original identities
  edit next = image;
  for (const auto &[id, replacement] : masks)
    {
      auto [it, inserted]
          = next.masks.emplace (replacement, source.masks.at (id));
      if (!inserted)
        return order_error::duplicate_mask;
      auto &part = it->second;
      part.producer = instances.at (part.producer);
      if (auto *group = std::get_if<mask_group> (&part.value))
        for (auto &member : *group)
          if (masks.contains (member.child))
            member.child = masks.at (member.child);
    }
  for (auto &item : copies)
    {
      if (item.coverage && masks.contains (*item.coverage))
        item.coverage = masks.at (*item.coverage);
      if (auto *layer = std::get_if<overlay> (&item.params);
          layer && !layer->revision && layer->through
          && instances.contains (*layer->through))
        layer->through = instances.at (*layer->through);
    }
  next.stack.insert (next.stack.begin () + position, copies.begin (),
                     copies.end ());
  return _accept (image, std::move (next));
}

order_error
append_instances (edit &image, const edit &fragment, instance_id first_new,
                  mask_id first_new_mask)
{
  if (const auto error = validate_order (fragment); error != order_error::none)
    return error;
  return _copy (image, fragment, fragment.stack, image.stack.size (),
                first_new, first_new_mask);
}

order_error
duplicate_instances (edit &image, instance_id first, instance_id last,
                     instance_id first_new, mask_id first_new_mask)
{
  const auto begin = std::ranges::find (image.stack, first, &instance::id);
  const auto end = std::ranges::find (image.stack, last, &instance::id);
  if (begin == image.stack.end () || end == image.stack.end ())
    return order_error::missing_instance;
  if (begin > end)
    return order_error::invalid_range;
  return _copy (image, image, { begin, end + 1 },
                end + 1 - image.stack.begin (), first_new, first_new_mask);
}
}
