/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_facts.h"
#include "ui/masks/editor.hpp"

#include <algorithm>
#include <format>
#include <glib/gi18n.h>

namespace dt
{
mask_editor::row
mask_editor::default_group (tree &t) const
{
  const auto id = t.root ();
  t.write (id) = mask{ t.change.target, mask_group{} };
  return masks::apply_layout (t, row{ id }, library.initial (default_layout),
                              masks::apply_mode::replace, {});
}

void
mask_editor::close_presets ()
{
  if (!preset_menu)
    return;
  gtk_popover_popdown (preset_menu.get ());
  gtk_widget_unparent (GTK_WIDGET (preset_menu.get ()));
  preset_menu.reset ();
}

void
mask_editor::read_layouts (std::string name, std::optional<std::string> data)
{
  if (writing_layout)
    return;
  if (layouts)
    layouts->cancel ();
  const auto folder = preferences ? preferences->file ().parent_path ()
                                  : std::filesystem::path{};
  writing_layout = !name.empty ();
  layouts = workers.submit (
      [path = database, folder, name = std::move (name),
       data = std::move (data)] (std::stop_token stop)
        {
          auto store = name.empty () ? catalog_store::read_only (path)
                                     : catalog_store::existing (path);
          if (!name.empty ())
            save_setting (store, "mask layouts", name, data);
          auto lib = masks::load_presets (folder);
          for (const auto &[label, bytes] :
               saved_settings (store, "mask layouts"))
            {
              check_canceled (stop);
              lib.presets.push_back ({ "user:" + label,
                                       label,
                                       {},
                                       masks::decode_layout (bytes) });
            }
          return lib;
        },
      done.remote ());
}

void
mask_editor::presets ()
{
  listing = binding;
  read_layouts ();
}

void
mask_editor::save_layout (std::string name)
{
  if (name.empty ())
    throw std::invalid_argument (_ ("please give the preset a name"));
  if (std::ranges::any_of (
          library.presets, [&] (const auto &p)
            { return !p.id.starts_with ("user:") && p.name == name; }))
    throw std::invalid_argument (
        _ ("this is a reserved preset name, please pick another one"));
  const auto group = selected_group ();
  auto nodes = group ? masks::groups (*editor.current (), group->id)
                     : library.initial (default_layout);
  listing.reset ();
  read_layouts (std::move (name), masks::encode_layout (nodes));
}

void
mask_editor::apply_preset (const masks::preset &preset, masks::apply_mode mode)
{
  const auto selected = selected_group ();
  auto apply = bound_action (
      [this, selected, preset, mode]
        {
          change (
              [&] (tree &t)
                {
                  if (!t.change.coverage && mode != masks::apply_mode::replace)
                    default_group (t);
                  const auto group = selected ? *selected : row{ t.root () };
                  if (!group.parent && mode == masks::apply_mode::replace)
                    t.write (group.id) = mask{ t.change.target, mask_group{} };
                  focus_one (masks::apply_layout (t, group, preset.nodes, mode,
                                                  preset.name));
                });
        });
  const bool discard
      = mode == masks::apply_mode::replace
        && has_elements (selected ? selected->id : item ()->coverage);
  if (discard)
    confirm (menu, _ ("apply mask layout preset?"),
             _ ("replace this group and remove its elements?"),
             std::move (apply));
  else
    apply ();
}

void
mask_editor::show_presets ()
{
  close_presets ();
  preset_menu = gtk::hold (GTK_POPOVER (gtk_popover_new ()));
  auto *pop = preset_menu.get ();
  gtk_widget_set_parent (GTK_WIDGET (pop), menu);
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                  GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width (scroll, true);
  gtk_scrolled_window_set_propagate_natural_height (scroll, true);
  gtk_scrolled_window_set_max_content_height (
      scroll, std::max (100, gtk_widget_get_height (
                                 GTK_WIDGET (gtk_widget_get_root (menu)))
                                 * 2 / 3));
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (box));
  gtk_popover_set_child (pop, GTK_WIDGET (scroll));
  const auto add = [&] (GtkBox *row, const char *icon, const char *label,
                        std::string id, action run)
    {
      auto *w = icon ? gtk_button_new_from_icon_name (icon)
                     : gtk_button_new_with_label (label);
      gtk_widget_set_name (w, id.c_str ());
      gtk_widget_add_css_class (w, "flat");
      gtk_widget_set_tooltip_text (w, label);
      if (!icon)
        gtk_widget_set_hexpand (w, true);
      gtk::on (w, "clicked",
               [weak = gtk::weak (pop), apply = bound_action (std::move (run))]
                 {
                   if (auto *popup = weak.get ();
                       popup && gtk_widget_get_mapped (GTK_WIDGET (popup)))
                     {
                       gtk_popover_popdown (popup);
                       apply ();
                     }
                 });
      gtk_box_append (row, w);
      return w;
    };
  const auto heading = [&] (const char *label)
    {
      auto *title = gtk_label_new (label);
      gtk_widget_add_css_class (title, "dim-label");
      gtk_box_append (box, title);
    };
  heading (_ ("built-in presets"));
  bool user = false;
  for (const auto &p : library.presets)
    {
      const bool custom = p.id.starts_with ("user:");
      if (custom && !user)
        heading (_ ("user defined presets"));
      user = custom;
      auto *bar = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2));
      gtk_box_append (box, GTK_WIDGET (bar));
      if (custom)
        add (bar, "user-trash-symbolic", _ ("delete this preset"),
             "remove-" + p.id,
             [this, name = p.name]
               {
                 confirm (menu, _ ("delete this preset?"), name.c_str (),
                          bound_action (
                              [this, name]
                                {
                                  listing.reset ();
                                  read_layouts (name);
                                }));
               });
      auto choose = [this, p = std::make_shared<const masks::preset> (p)] (
                        masks::apply_mode mode) { apply_preset (*p, mode); };

      auto *name = add (bar, nullptr, p.name.c_str (), "preset-" + p.id,
                        [choose] { choose (masks::apply_mode::add); });
      if (!p.description.empty ())
        gtk_widget_set_tooltip_text (name, p.description.c_str ());
      add (bar, "view-refresh-symbolic", _ ("replace this group"),
           "replace-" + p.id,
           [choose] { choose (masks::apply_mode::replace); });
      auto *merge_button = add (bar, "view-dual-symbolic", _ ("merge groups"),
                                "merge-" + p.id, [choose]
                                  { choose (masks::apply_mode::merge); });
      gtk_widget_set_sensitive (merge_button, p.nodes.size () > 1);
      add (bar, "list-add-symbolic", _ ("add as a group"), "add-" + p.id,
           [choose] { choose (masks::apply_mode::add); });
      auto *make_default
          = add (bar, "starred-symbolic",
                 _ ("use as the default group layout"), "default-" + p.id,
                 [this, id = p.id]
                   {
                     default_layout = id;
                     if (preferences)
                       preferences->set_text ("plugins/darkroom/masks",
                                              "default_group_preset", id);
                     update ();
                   });
      if (default_layout == p.id)
        gtk_widget_set_state_flags (make_default, GTK_STATE_FLAG_CHECKED,
                                    false);
    }
  heading (_ ("create new"));
  add (box, nullptr, _ ("save group layout"), "save-layout",
       [this]
         {
           auto *entry = gtk_entry_new ();
           gtk_widget_set_name (entry, "layout-name");
           gtk_entry_set_placeholder_text (GTK_ENTRY (entry),
                                           _ ("layout name"));
           gtk_box_prepend (body, entry);
           controls.push_back (gtk::connect (
               entry, "activate",
               bound_action (
                   [this, entry]
                     {
                       try
                         {
                           save_layout (
                               gtk_editable_get_text (GTK_EDITABLE (entry)));
                           update ();
                         }
                       catch (const std::exception &e)
                         {
                           gtk_label_set_text (error, e.what ());
                           gtk_widget_set_visible (GTK_WIDGET (error), true);
                         }
                     })));
           gtk_widget_grab_focus (entry);
         });
  add (box, nullptr, _ ("reset mask"), "reset-layout",
       [this] { reset_mask (); });
  gtk_popover_popup (pop);
}

void
mask_editor::preset_notes (GtkBox *box, const mask_group &group)
{
  const auto it = library.notes.find (group.note);
  if (!show_notes || it == library.notes.end () || it->second.empty ())
    return;
  if (note != group.note)
    {
      note = group.note;
      note_page = 0;
    }
  const auto &pages = it->second;
  note_page %= pages.size ();
  auto *section = GTK_EXPANDER (gtk_expander_new (_ ("help")));
  gtk_widget_set_name (GTK_WIDGET (section), "preset-note");
  gtk_expander_set_expanded (section, true);
  auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  auto *text = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_wrap (text, true);
  gtk_label_set_max_width_chars (text, 28);
  gtk_label_set_xalign (text, 0);
  const char *page = pages[note_page].c_str ();
  if (pango_parse_markup (page, -1, 0, nullptr, nullptr, nullptr, nullptr))
    gtk_label_set_markup (text, page);
  else
    gtk_label_set_text (text, page);
  gtk_box_append (body, GTK_WIDGET (text));
  if (pages.size () > 1)
    {
      auto *bar = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 1));
      button (bar, "go-previous-symbolic", _ ("previous note"),
              [this, n = pages.size ()]
                {
                  note_page = (note_page + n - 1) % n;
                  update ();
                });
      auto *label = gtk_label_new (
          std::format ("{} / {}", note_page + 1, pages.size ()).c_str ());
      gtk_widget_set_hexpand (label, true);
      gtk_box_append (bar, label);
      button (bar, "go-next-symbolic", _ ("next note"),
              [this]
                {
                  ++note_page;
                  update ();
                });
      gtk_box_append (body, GTK_WIDGET (bar));
    }
  gtk_expander_set_child (section, GTK_WIDGET (body));
  gtk_box_append (box, GTK_WIDGET (section));
}
}
