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
      const auto &doc = editor->current ()->document;
      revision_resources resources;
      const auto next = checked (preview_styles (d.store (), doc.version ().id,
                                                 doc.editor.current (), styles,
                                                 mode, resources));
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
  for (const auto &[target, error] : change->refused)
    d.report (error.reason ? _ (error.reason) : explain (error),
              severity::warning);
  d.history ().record (std::move (*change));
}

namespace
{
struct row
{
  std::optional<instance_id> original, current;
  GtkCheckButton *include, *reset, *update;
};

struct choices
{
  std::vector<row> rows;

  std::pair<part_selection, part_selection>
  read () const
  {
    part_selection keep, update;
    for (const auto &[original, current, include, reset, replace] : rows)
      {
        const bool changed = replace && gtk_check_button_get_active (replace);
        if (!changed && !gtk_check_button_get_active (include))
          continue;
        const bool from_history = changed || (!original && current);
        auto &selection = from_history ? update : keep;
        if (const auto id = from_history ? current : original)
          {
            selection.include.insert (*id);
            if (gtk_check_button_get_active (reset))
              selection.reset.insert (*id);
          }
        else
          selection.order = true;
      }
    if (keep.include.empty () && update.include.empty ())
      throw std::invalid_argument (_ ("select at least one module"));
    return { std::move (keep), std::move (update) };
  }
};

enum class list_mode
{
  history,
  create,
  edit
};

choices
_list (GtkBox *box, const edit_style &style, const part_selection &selection,
       list_mode mode, const edit_style *history = nullptr)
{
  choices entries;
  auto &links = gtk::attach<gtk::connections> (box);
  auto *grid = GTK_GRID (gtk_grid_new ());
  gtk_grid_set_column_spacing (grid, 12);
  gtk_box_append (box, GTK_WIDGET (grid));
  const auto heading = [grid] (int column, const char *name)
    {
      auto *label = gtk_label_new (name);
      if (!column)
        gtk_label_set_xalign (GTK_LABEL (label), 0);
      gtk_grid_attach (grid, label, column, 0, 1, 1);
    };
  heading (0, history ? _ ("keep") : _ ("include"));
  heading (1, _ ("reset"));
  if (history)
    heading (2, _ ("update"));
  std::vector<GtkCheckButton *> group;
  const auto add
      = [&] (const instance *item, std::optional<instance_id> original,
             std::optional<instance_id> current)
    {
      std::string label = _ ("module order");
      if (item)
        {
          label = _ (operation (item->params.name).label);
          if (!item->name.empty ())
            label += " " + item->name;
          if (!item->enabled)
            label += _ (" (off)");
          if (item->coverage)
            label += _ (" (mask)");
        }
      auto *include = GTK_CHECK_BUTTON (
          gtk_check_button_new_with_label (label.c_str ()));
      gtk_widget_set_hexpand (GTK_WIDGET (include), true);
      gtk_check_button_set_active (
          include, item ? original && selection.include.contains (*original)
                        : selection.order);
      const auto index = int (entries.rows.size ()) + 1;
      gtk_grid_attach (grid, GTK_WIDGET (include), 0, index, 1, 1);
      const auto option = [&] (int column, const char *text)
        {
          auto *check = gtk_check_button_new ();
          gtk_widget_set_halign (check, GTK_ALIGN_CENTER);
          const auto caption = std::string (text) + " " + label;
          gtk_accessible_update_property (GTK_ACCESSIBLE (check),
                                          GTK_ACCESSIBLE_PROPERTY_LABEL,
                                          caption.c_str (), -1);
          gtk_widget_set_tooltip_text (check, caption.c_str ());
          gtk_grid_attach (grid, check, column, index, 1, 1);
          return GTK_CHECK_BUTTON (check);
        };
      auto *reset = item ? option (1, _ ("reset")) : nullptr;
      auto *update = history && (!item || (original && current))
                         ? option (2, _ ("update"))
                         : nullptr;
      if (reset)
        {
          gtk_check_button_set_active (
              reset, original && selection.reset.contains (*original));
          links.push_back (
              gtk::connect (reset, "toggled",
                            [=]
                              {
                                if (gtk_check_button_get_active (reset))
                                  gtk_check_button_set_active (
                                      update ? update : include, true);
                              }));
        }
      if (update)
        links.push_back (gtk::connect (
            update, "toggled",
            [=]
              {
                gtk_check_button_set_active (
                    include, !gtk_check_button_get_active (update));
              }));
      links.push_back (gtk::connect (
          include, "toggled",
          [=]
            {
              if (gtk_check_button_get_active (include) && update)
                gtk_check_button_set_active (update, false);
              if (reset && !gtk_check_button_get_active (include)
                  && !(update && gtk_check_button_get_active (update)))
                gtk_check_button_set_active (reset, false);
            }));
      entries.rows.emplace_back (original, current, include, reset, update);
      if (mode == list_mode::create || (item && !update))
        group.push_back (include);
    };
  const auto matches = history
                           ? match_parts (style.fragment, history->fragment)
                           : std::map<instance_id, instance_id>{};
  std::map<instance_id, instance_id> current;
  for (const auto &[from, to] : matches)
    current.emplace (to, from);
  if (mode != list_mode::history)
    add (nullptr, {}, {});
  for (const auto &item : style.fragment->stack)
    add (&item, item.id,
         current.contains (item.id) ? std::optional{ current.at (item.id) }
                                    : std::nullopt);
  if (history)
    for (const auto &item : history->fragment->stack)
      if (!matches.contains (item.id))
        add (&item, {}, item.id);
  if (mode == list_mode::history)
    add (nullptr, {}, {});
  auto *actions = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  gtk_box_append (box, GTK_WIDGET (actions));
  for (bool all : { true, false })
    {
      auto *button = gtk_button_new_with_label (all ? _ ("select all")
                                                    : _ ("select none"));
      gtk_box_append (actions, button);
      links.push_back (gtk::connect (button, "clicked",
                                     [group, all]
                                       {
                                         for (auto *entry : group)
                                           gtk_check_button_set_active (entry,
                                                                        all);
                                       }));
    }
  return entries;
}
}

void
select_parts (GtkWidget *parent, const edit_style &source,
              const part_selection &selection, bool paste,
              std::function<void (const part_selection &, paste_mode)> accept)
{
  if (source.fragment->stack.empty ())
    throw std::invalid_argument (_ ("no edits to copy"));
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  const auto entries = _list (box, source, selection, list_mode::history);
  menu_action overwrite;
  if (paste)
    overwrite
        = { _ ("overwrite"), [accept, entries]
              { accept (entries.read ().first, paste_mode::overwrite); } };
  recipe_dialog (
      parent, paste ? _ ("select parts to paste") : _ ("select parts to copy"),
      box, paste ? _ ("append") : _ ("ok"), [entries, accept]
        { accept (entries.read ().first, paste_mode::append); },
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
  std::optional<edit_style> history;
  if (!name.empty ())
    {
      const auto targets = d.targets (false);
      if (targets.versions.size () == 1)
        if (const auto version
            = find_version (d.store (), targets.versions.front ());
            version && version->head)
          history = source_parts (d, targets);
    }
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  auto *title = recipe_entry (box, _ ("style name"), name);
  auto *description
      = recipe_entry (box, _ ("description"), options.description);
  part_selection initial{
    .reset = source.fragment.choices ().reset,
    .order = name.empty () || !source.fragment.choices ().order.empty ()
  };
  for (const auto &item : source.fragment->stack)
    {
      const auto &spec = operation (item.params.name);
      if (!name.empty ()
          || (!spec.unsafe_copy && !(d.editor () && spec.adapt_mosaic)))
        initial.include.insert (item.id);
    }
  auto entries = _list (box, source, initial,
                        name.empty () ? list_mode::create : list_mode::edit,
                        history ? &*history : nullptr);
  auto *duplicate = name.empty ()
                        ? nullptr
                        : recipe_check (box, _ ("create duplicate"), false);
  return recipe_dialog (
      receiver, name.empty () ? _ ("create style") : _ ("edit style"), box,
      _ ("save"),
      [=, &d, source = std::move (source), history = std::move (history),
       entries = std::move (entries)]
        {
          auto [keep, update] = entries.read ();
          if (keep.order && history
              && source.fragment.choices ().order.empty ())
            update.order = true;
          const auto choice = select_style (
              source, keep, history ? &*history : nullptr, update);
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
