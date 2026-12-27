/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/presets.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"

#include <glib/gi18n.h>

namespace dt
{
edit_style
source_parts (desk &d, const browse_targets &targets)
{
  if (auto *editor = d.editor (); editor && editor->current ())
    {
      const auto &doc = editor->current ()->document;
      return { checked (detach (doc.editor.current ())), doc.resources };
    }
  if (targets.versions.size () != 1)
    throw std::invalid_argument (_ ("select one photograph"));
  const auto version = find_version (d.store (), targets.versions.front ());
  if (!version || !version->head)
    throw std::invalid_argument (_ ("no edits to copy"));
  const auto source = load_owned_revision (d.store (), *version->head);
  return { checked (detach (source.root)), source.resources };
}

void
apply_parts (desk &d, const std::vector<version_info> &targets,
             std::span<const edit_style> styles, paste_mode mode,
             bool duplicate)
{
  if (auto *editor = d.editor (); editor && editor->current ())
    {
      const auto before = editor->current ()->document.editor.current ();
      revision_resources resources;
      const auto next
          = checked (preview_styles (before, styles, mode, resources));
      editor->panels ()->apply_recipe (next, std::move (resources));
      return;
    }
  if (duplicate)
    {
      d.history ().record (duplicate_with_styles (d.store (), d.events (),
                                                  targets, styles, mode));
      return;
    }
  auto change = apply_styles (d.store (), d.events (), targets, styles, mode);
  if (!change)
    throw std::invalid_argument (
        _ ("a photograph changed before the style was applied"));
  for (const auto &refusal : change->refused)
    d.report (explain (refusal.reason), severity::warning);
  d.history ().record (std::move (*change));
}

namespace
{
using buttons = std::map<instance_id, GtkCheckButton *>;

buttons
_list (GtkBox *box, const edit_style &style,
       const std::set<instance_id> &selection)
{
  buttons entries;
  for (const auto &item : style.fragment->stack)
    {
      const auto &spec = operation (item.params.name);
      std::string label = _ (spec.label);
      if (!item.name.empty ())
        label += " " + item.name;
      if (!item.enabled)
        label += _ (" (off)");
      if (item.coverage)
        label += _ (" (mask)");
      entries.emplace (item.id, recipe_check (box, label.c_str (),
                                              selection.contains (item.id)));
    }
  auto *actions = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  gtk_box_append (box, GTK_WIDGET (actions));
  auto &links = gtk::attach<gtk::connections> (box);
  for (bool all : { true, false })
    {
      auto *button = gtk_button_new_with_label (all ? _ ("select all")
                                                    : _ ("select none"));
      gtk_box_append (actions, button);
      links.push_back (
          gtk::connect (button, "clicked",
                        [entries, all]
                          {
                            for (const auto &[id, entry] : entries)
                              gtk_check_button_set_active (entry, all);
                          }));
    }
  return entries;
}

std::set<instance_id>
_selected (const buttons &entries)
{
  std::set<instance_id> selected;
  for (const auto &[id, button] : entries)
    if (gtk_check_button_get_active (button))
      selected.insert (id);
  return selected;
}
}

void
select_parts (
    GtkWidget *parent, const edit_style &source,
    const std::set<instance_id> &selection, bool paste,
    std::function<void (const std::set<instance_id> &, paste_mode)> accept)
{
  if (source.fragment->stack.empty ())
    throw std::invalid_argument (_ ("no edits to copy"));
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  const auto entries = _list (box, source, selection);
  menu_action overwrite;
  if (paste)
    overwrite = { _ ("overwrite"), [accept, entries]
                    { accept (_selected (entries), paste_mode::overwrite); } };
  recipe_dialog (
      parent, paste ? _ ("select parts to paste") : _ ("select parts to copy"),
      box, paste ? _ ("append") : _ ("ok"),
      [entries, accept] { accept (_selected (entries), paste_mode::append); },
      std::move (overwrite));
}

GtkWidget *
edit_style_dialog (desk &d, GtkWidget *receiver, edit_style source,
                   const std::string &name,
                   std::function<void (const std::string &)> saved)
{
  if (source.fragment->stack.empty ())
    throw std::invalid_argument (
        _ ("cannot create a style from an unaltered image"));
  const auto options = name.empty () ? recipe_options{}
                                     : recipe_settings (d.store (), {}, name);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  auto *title = recipe_entry (box, _ ("style name"), name);
  auto *description
      = recipe_entry (box, _ ("description"), options.description);
  std::set<instance_id> initial;
  for (const auto &item : source.fragment->stack)
    if (!name.empty () || !operation (item.params.name).unsafe_copy)
      initial.insert (item.id);
  auto entries = _list (box, source, initial);
  auto *duplicate = name.empty ()
                        ? nullptr
                        : recipe_check (box, _ ("create duplicate"), false);
  return recipe_dialog (
      receiver, name.empty () ? _ ("create style") : _ ("edit style"), box,
      _ ("save"),
      [=, &d, source = std::move (source), entries = std::move (entries)]
        {
          const auto choice = choose_parts (source, _selected (entries));
          auto next = options;
          next.description = gtk_editable_get_text (description);
          save_style (d.store (), gtk_editable_get_text (title),
                      choice.fragment, choice.resources, next,
                      duplicate && gtk_check_button_get_active (duplicate)
                          ? ""
                          : name);
          d.events ().publish (catalog_change{});
          if (saved)
            saved (gtk_editable_get_text (title));
        });
}
}
