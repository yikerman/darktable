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
             const edit_style &style, paste_mode mode, bool duplicate)
{
  if (auto *editor = d.editor (); editor && editor->current ())
    {
      const auto before = editor->current ()->document.editor.current ();
      const auto next = checked (preview_style (before, style.fragment, mode));
      editor->panels ()->apply_recipe (next, style.resources);
      return;
    }
  if (duplicate)
    {
      d.history ().record (duplicate_with_style (d.store (), d.events (),
                                                 targets, style, mode));
      return;
    }
  auto change = apply_style (d.store (), d.events (), targets, style, mode);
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
_list (GtkBox *box, const edit_style &style, bool safe)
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
                                              !safe || !spec.unsafe_copy));
    }
  return entries;
}

edit_style
_selected (const edit_style &source, const buttons &entries)
{
  std::set<instance_id> selected;
  for (const auto &[id, button] : entries)
    if (gtk_check_button_get_active (button))
      selected.insert (id);
  return choose_parts (source, selected);
}
}

void
select_parts (GtkWidget *parent, const char *label, edit_style source,
              bool safe, std::function<void (edit_style)> accept)
{
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  auto entries = _list (box, source, safe);
  recipe_dialog (parent, label, box, _ ("ok"),
                 [source = std::move (source), entries = std::move (entries),
                  accept] { accept (_selected (source, entries)); });
}

void
edit_style_dialog (desk &d, GtkWidget *receiver, edit_style source,
                   const std::string &name, std::function<void ()> saved)
{
  const auto options = name.empty () ? recipe_options{}
                                     : recipe_settings (d.store (), {}, name);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  auto *title = recipe_entry (box, _ ("style name"), name);
  auto *description
      = recipe_entry (box, _ ("description"), options.description);
  auto entries = _list (box, source, name.empty ());
  auto *duplicate = name.empty ()
                        ? nullptr
                        : recipe_check (box, _ ("create duplicate"), false);
  recipe_dialog (
      receiver, name.empty () ? _ ("create style") : _ ("edit style"), box,
      _ ("save"),
      [=, &d, source = std::move (source), entries = std::move (entries)]
        {
          const auto choice = _selected (source, entries);
          auto next = options;
          next.description = gtk_editable_get_text (description);
          save_style (d.store (), gtk_editable_get_text (title),
                      choice.fragment, choice.resources, next,
                      duplicate && gtk_check_button_get_active (duplicate)
                          ? ""
                          : name);
          d.events ().publish (catalog_change{});
          if (saved)
            saved ();
        });
}
}
