/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/tree.hpp"

#include <ranges>

namespace dt::masks
{
std::vector<entry>
rows (const edit &image, std::optional<mask_id> root)
{
  std::vector<entry> out, pending;
  std::set<mask_id> seen;
  if (root)
    pending.push_back ({ { *root }, 0 });
  while (!pending.empty ())
    {
      const auto current = pending.back ();
      pending.pop_back ();
      out.push_back (current);
      const auto id = current.at.id;
      if (current.at.parent
          && image.masks.at (*current.at.parent).producer
                 != image.masks.at (id).producer)
        continue;
      if (!seen.insert (id).second)
        continue;
      if (const auto *g = std::get_if<mask_group> (&image.masks.at (id).value))
        for (std::size_t i = 0; i < g->members.size (); ++i)
          pending.push_back (
              { { g->members[i].child, id, i }, current.depth + 1 });
    }
  return out;
}

std::set<mask_id>
unused (const edit &image)
{
  std::vector<mask_id> roots;
  for (const auto &item : image.stack)
    if (item.coverage)
      roots.push_back (*item.coverage);
  const auto used = mask_closure (image.masks, std::move (roots));
  std::set<mask_id> retired;
  for (const auto id : image.masks | std::views::keys)
    if (!used.contains (id))
      retired.insert (id);
  return retired;
}

tree::tree (const edit &image, const instance &item, std::int64_t &last)
    : change{ item.id, item.coverage }, image (image), last (last)
{
  if (!image.masks.empty ())
    last = std::max (last, image.masks.rbegin ()->first.value);
}

const mask &
tree::read (mask_id id) const
{
  const auto it = change.changes.find (id);
  return it == change.changes.end () ? image.masks.at (id) : it->second;
}

mask &
tree::write (mask_id id)
{
  return change.changes.try_emplace (id, read (id)).first->second;
}

mask_group &
tree::group (mask_id id)
{
  return std::get<mask_group> (write (id).value);
}

mask_member &
tree::edge (row at)
{
  auto &member = group (at.parent.value ()).members.at (at.index);
  pre (member.child == at.id);
  return member;
}

mask_id
tree::create (mask form)
{
  if (last == INT64_MAX)
    throw std::overflow_error ("no mask identities left");
  mask_id id{ ++last };
  if (!std::holds_alternative<operation_raster> (form.value))
    form.producer = change.target;
  change.changes.emplace (id, std::move (form));
  return id;
}

mask_id
tree::root ()
{
  const auto prior = change.coverage;
  if (prior && read (*prior).producer == change.target
      && std::holds_alternative<mask_group> (read (*prior).value))
    return *prior;
  const auto root = create (mask{ change.target, mask_group{} });
  change.coverage = root;
  if (prior)
    add (root, mask_member{ *prior, DT_MASKS_COMBINE_MAXIMUM });
  return root;
}

row
tree::add (mask_id parent, mask_member member)
{
  auto &g = group (parent);
  member.combine = g.combine;
  g.members.push_back (member);
  return { member.child, parent, g.members.size () - 1 };
}

row
tree::add (mask_id parent, mask form)
{
  return add (parent, mask_member{ create (std::move (form)),
                                   DT_MASKS_COMBINE_MAXIMUM });
}

void
tree::remove (row at)
{
  if (!at.parent)
    {
      change.coverage.reset ();
      return;
    }
  auto &v = group (*at.parent).members;
  v.erase (v.begin () + at.index);
}

void
tree::combine (mask_id id, dt_masks_combine_t rule)
{
  auto &g = group (id);
  g.combine = rule;
  for (auto &m : g.members)
    m.combine = rule;
}

row
tree::move (row at, int delta)
{
  auto &v = group (at.parent.value ()).members;
  const auto to = at.index + delta;
  if (to < v.size ())
    {
      std::swap (v[at.index], v[to]);
      std::swap (v[at.index].combine, v[to].combine);
      at.index = to;
    }
  return at;
}

row
tree::drop (row from, row to, bool inside)
{
  const auto parent = inside ? to.id : to.parent.value ();
  if (mask_closure (image.masks, { from.id }).contains (parent))
    return from;
  if (!inside && from.parent == to.parent)
    {
      const int step = from.index < to.index ? 1 : -1;
      while (from.index != to.index)
        from = move (from, step);
      return from;
    }
  auto member = edge (from);
  remove (from);
  if (inside)
    return add (parent, member);
  auto &g = group (parent);
  member.combine = g.combine;
  g.members.insert (g.members.begin () + to.index, member);
  return { from.id, parent, to.index };
}

row
tree::wrap (std::vector<row> picks)
{
  std::ranges::sort (picks, {}, &row::index);
  const auto first = picks.front ();
  const auto parent = first.parent.value ();
  auto &g = group (parent);
  mask_group nested;
  nested.combine = g.combine;
  for (const auto &p : picks)
    {
      pre (p.parent == parent);
      nested.members.push_back (edge (p));
    }
  const auto rule = g.members[first.index].combine;
  for (const auto &p : picks | std::views::reverse)
    remove (p);
  const auto id = create ({ change.target, std::move (nested) });
  g.members.insert (g.members.begin () + first.index, { id, rule });
  return { id, parent, first.index };
}

row
tree::unlink (row at)
{
  const auto copy = create (read (at.id));
  edge (at).child = copy;
  at.id = copy;
  return at;
}
}
