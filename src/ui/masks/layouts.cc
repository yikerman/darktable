/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/layouts.h"

#include <glib.h>
#include <glib/gi18n.h>

namespace dt::masks
{
layout
groups (const edit &image, mask_id id)
{
  layout result;
  const auto visit = [&] (this const auto &self, mask_id current, int parent,
                          int depth) -> void
    {
      const auto &m = image.masks.at (current);
      if (const auto *g = std::get_if<mask_group> (&m.value))
        {
          if (depth > 8 || result.size () == 65536)
            throw std::invalid_argument (_ ("mask layout too large"));
          const int index = result.size ();
          result.push_back ({ parent, g->combine, m.opacity, m.name });
          for (const auto &member : g->members)
            self (member.child, index, depth + 1);
        }
    };
  visit (id, -1, 0);
  return result;
}

std::string
encode_layout (const layout &nodes)
{
  GVariantBuilder builder;
  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(iids)"));
  for (const auto &n : nodes)
    g_variant_builder_add (&builder, "(iids)", n.parent, int (n.rule),
                           double (n.opacity), n.name.c_str ());
  g_autoptr (GVariant) data
      = g_variant_ref_sink (g_variant_builder_end (&builder));
  g_autofree char *text = g_variant_print (data, false);
  return text;
}

layout
decode_layout (const std::string &value)
{
  g_autoptr (GVariant) data = g_variant_parse (
      G_VARIANT_TYPE ("a(iids)"), value.c_str (), nullptr, nullptr, nullptr);
  if (!data || !g_variant_n_children (data)
      || g_variant_n_children (data) > 65536)
    throw std::invalid_argument (_ ("invalid mask layout"));
  layout out;
  std::vector<int> levels;
  for (std::size_t i = 0; i < g_variant_n_children (data); ++i)
    {
      int parent, rule;
      double opacity;
      const char *name;
      g_variant_get_child (data, i, "(iid&s)", &parent, &rule, &opacity,
                           &name);
      if ((i == 0 ? parent != -1 : parent < 0 || std::size_t (parent) >= i)
          || rule < DT_MASKS_COMBINE_MAXIMUM || rule > DT_MASKS_COMBINE_SCREEN
          || !(opacity >= 0 && opacity <= 1)
          || std::string_view (name).size () > 1024)
        throw std::invalid_argument (_ ("invalid mask layout"));
      levels.push_back (parent < 0 ? 0 : levels[parent] + 1);
      if (levels.back () > 8)
        throw std::invalid_argument (_ ("invalid mask layout"));
      out.push_back (
          { parent, dt_masks_combine_t (rule), float (opacity), name });
    }
  return out;
}

layout
preset_library::initial (std::string_view id) const
{
  const auto p = std::ranges::find (presets, id, &preset::id);
  if (p == presets.end ())
    return { { -1, DT_MASKS_COMBINE_MAXIMUM, 1, {} } };
  return p->nodes;
}

row
apply_layout (tree &edit, row target, const layout &nodes, apply_mode mode,
              const std::string &name)
{
  auto group = target;
  if (mode == apply_mode::add)
    group = edit.add (target.id, mask{ edit.change.target, mask_group{} });
  if (mode == apply_mode::replace)
    edit.group (group.id).members.clear ();
  if (mode != apply_mode::merge)
    {
      edit.combine (group.id, nodes.front ().rule);
      edit.group (group.id).note = nodes.front ().note;
      auto &m = edit.write (group.id);
      m.opacity = nodes.front ().opacity;
      if (mode == apply_mode::add)
        m.name = name;
    }
  std::vector<row> ids{ group };
  for (std::size_t i = 1; i < nodes.size (); ++i)
    {
      const auto &n = nodes[i];
      mask_group child;
      child.combine = n.rule;
      child.note = n.note;
      ids.push_back (edit.add (ids[n.parent].id, mask{ edit.change.target,
                                                       std::move (child),
                                                       n.opacity,
                                                       false,
                                                       true,
                                                       {},
                                                       n.name }));
    }
  return mode == apply_mode::replace && !target.parent && ids.size () > 1
             ? ids[1]
             : group;
}
}
