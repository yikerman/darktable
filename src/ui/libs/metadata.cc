/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/keywords.h"
#include "core/geo.h"
#include "ui/gui/desktop/input.h"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"

namespace dt::labels
{
std::string
encode_metadata (const metadata_fields &values)
{
  GVariantBuilder b;
  g_variant_builder_init (&b, G_VARIANT_TYPE ("a{ss}"));
  for (const auto &[key, value] : values)
    g_variant_builder_add (&b, "{ss}", key.c_str (), value.c_str ());
  g_autoptr (GVariant) data = g_variant_ref_sink (g_variant_builder_end (&b));
  g_autofree char *text = g_variant_print (data, false);
  return text;
}

metadata_fields
decode_metadata (const std::string &value)
{
  g_autoptr (GVariant) data = g_variant_parse (
      G_VARIANT_TYPE ("a{ss}"), value.c_str (), nullptr, nullptr, nullptr);
  if (!data)
    throw std::invalid_argument (_ ("invalid metadata preset"));
  metadata_fields fields;
  GVariantIter it;
  g_variant_iter_init (&it, data);
  const char *key, *text;
  while (g_variant_iter_next (&it, "{&s&s}", &key, &text))
    fields.emplace (key, text);
  return fields;
}

namespace
{
std::map<std::string, std::string>
_rights ()
{
  auto rights = [] (const char *value)
    { return encode_metadata ({ { "rights", value } }); };
  return {
    { _ ("all rights reserved"), rights (_ ("all rights reserved")) },
    { _ ("CC BY"), rights (_ ("Creative Commons Attribution (CC BY)")) },
    { _ ("CC BY-NC"),
      rights (_ ("Creative Commons Attribution-NonCommercial (CC BY-NC)")) },
    { _ ("CC BY-NC-ND"),
      rights (_ ("Creative Commons Attribution-NonCommercial-NoDerivs (CC "
                 "BY-NC-ND)")) },
    { _ ("CC BY-NC-SA"),
      rights (_ ("Creative Commons Attribution-NonCommercial-ShareAlike (CC "
                 "BY-NC-SA)")) },
    { _ ("CC BY-ND"),
      rights (_ ("Creative Commons Attribution-NoDerivs (CC BY-ND)")) },
    { _ ("CC BY-SA"),
      rights (_ ("Creative Commons Attribution-ShareAlike (CC BY-SA)")) }
  };
}

struct field
{
  GtkTextBuffer *buffer;
  GtkWidget *placeholder, *label, *overlay;
  std::string original;
  bool mixed = false;

  std::string
  text () const
  {
    GtkTextIter first, last;
    gtk_text_buffer_get_bounds (buffer, &first, &last);
    g_autofree char *s
        = gtk_text_buffer_get_text (buffer, &first, &last, true);
    return s;
  }
};

struct editor : std::enable_shared_from_this<editor>
{
  desk &d;
  GtkBox *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  GtkGrid *grid = GTK_GRID (gtk_grid_new ());
  GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
  std::map<std::string, field> fields;
  field_values values;
  field_list layout;
  std::vector<version_id> photos;
  metadata_patch patch;
  bool loading = false, dirty = true;
  gtk::connections links;
  edit_events::subscription listener;

  explicit editor (desk &d) : d (d) {}

  void
  commit (const metadata_patch &changes)
  {
    if (changes.empty () || photos.empty ())
      return;
    for (const auto &[key, value] : changes)
      if (value && !value->empty ())
        {
          if (key == "gps")
            geo::parse_point (*value);
          if (key == "capture_time")
            geo::parse_time (*value);
        }
    d.history ().record (change_facts (d.store (), d.events (), photos,
                                       { .metadata = changes }));
  }

  void
  save ()
  {
    commit (patch);
    patch.clear ();
  }

  void
  load (const std::string &key, field &f)
  {
    const auto &options = values[key];
    f.mixed = options.size () > 1;
    f.original = options.size () == 1 ? *options.begin () : "";
    gtk_label_set_text (GTK_LABEL (f.placeholder), _ ("leave unchanged"));
    gtk_widget_set_visible (f.placeholder, f.mixed);
    if (f.text () != f.original)
      {
        loading = true;
        gtk_text_buffer_set_text (f.buffer, f.original.c_str (), -1);
        loading = false;
      }
  }

  void
  update ()
  {
    if (auto order = editor_fields (d); order != layout)
      {
        layout = std::move (order);
        update_variables (d, layout);
        auto *manager = gtk_widget_get_layout_manager (GTK_WIDGET (grid));
        int row = 0;
        for (const auto &item : layout)
          {
            add (item.key, item.label.c_str ());
            const auto &f = fields.at (item.key);
            gtk_label_set_text (GTK_LABEL (f.label), item.label.c_str ());
            for (auto *cell : { f.label, f.overlay })
              {
                auto *child = GTK_GRID_LAYOUT_CHILD (
                    gtk_layout_manager_get_layout_child (manager, cell));
                gtk_grid_layout_child_set_row (child, row);
                gtk_widget_set_visible (cell, item.visible);
              }
            ++row;
          }
      }
    auto next = d.targets ().versions;
    if (next == photos && (!dirty || !patch.empty ()))
      return;
    save ();
    photos = std::move (next);
    values = selected_metadata (d.store (), photos);
    dirty = false;
    for (auto &[key, f] : fields)
      load (key, f);
    gtk_widget_set_sensitive (GTK_WIDGET (grid), !photos.empty ());
    gtk_widget_set_sensitive (buttons, false);
  }

  void
  finish (bool apply)
  {
    if (apply)
      save ();
    else
      patch.clear ();
    dirty = true;
    update ();
    gtk_window_set_focus (d.window (), nullptr);
  }

  std::string
  capture ()
  {
    update ();
    metadata_fields captured;
    for (const auto &[key, f] : fields)
      if (auto text = f.text (); !text.empty ())
        captured.emplace (key, std::move (text));
    return encode_metadata (captured);
  }

  void
  reset ()
  {
    update ();
    metadata_patch clear;
    for (const auto &item : layout)
      if (item.visible && !fields.at (item.key).original.empty ())
        clear[item.key] = "";
    commit (clear);
    finish (false);
  }

  void
  apply (const std::string &text)
  {
    const auto preset = decode_metadata (text);
    update ();
    commit (metadata_patch (preset.begin (), preset.end ()));
    finish (false);
  }

  void
  choices (GtkWidget *view, const std::string &key)
  {
    auto &f = fields.at (key);
    std::vector<menu_action> actions;
    for (const auto &option : values[key])
      if (f.mixed && !option.empty ())
        actions.push_back (
            { option, [buffer = f.buffer, option]
                { gtk_text_buffer_set_text (buffer, option.c_str (), -1); } });
    for (bool clear : { false, true })
      actions.push_back (
          { clear ? _ ("clear") : _ ("use camera value"),
            [weak = weak_from_this (), key, clear]
              {
                if (auto s = weak.lock ())
                  {
                    auto &field = s->fields.at (key);
                    gtk_text_buffer_set_text (field.buffer, "", -1);
                    s->patch[key] = clear ? std::optional<std::string> ("")
                                          : std::nullopt;
                    gtk_widget_set_sensitive (s->buttons, true);
                    gtk_label_set_text (GTK_LABEL (field.placeholder),
                                        clear ? _ ("cleared")
                                              : _ ("camera value"));
                    gtk_widget_set_visible (field.placeholder, true);
                  }
              } });
    popup_menu (view, std::move (actions));
  }

  void
  add (std::string key, const char *title)
  {
    if (fields.contains (key))
      return;
    const auto row = int (fields.size ());
    auto *label = gtk_label_new (title);
    gtk_label_set_xalign (GTK_LABEL (label), 0);
    gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars (GTK_LABEL (label), 18);
    gtk_widget_set_tooltip_text (label, _ ("double-click to reset"));
    bind_input (
        label,
        { .double_click = [weak = weak_from_this (), key] (pointer_sample)
            {
              if (auto s = weak.lock ())
                gtk_text_buffer_set_text (s->fields.at (key).buffer, "", -1);
            } });
    gtk_grid_attach (grid, label, 0, row, 1, 1);
    auto *overlay = gtk_overlay_new ();
    auto *view = gtk_text_view_new ();
    gtk_widget_set_name (view, key.c_str ());
    gtk_accessible_update_property (GTK_ACCESSIBLE (view),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
    gtk_text_view_set_accepts_tab (GTK_TEXT_VIEW (view), false);
    gtk_text_view_set_wrap_mode (GTK_TEXT_VIEW (view), GTK_WRAP_WORD_CHAR);
    gtk_widget_set_hexpand (view, true);
    auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
    gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                    GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_overlay_scrolling (scroll, false);
    gtk_scrolled_window_set_propagate_natural_height (scroll, true);
    gtk_scrolled_window_set_child (scroll, view);
    gtk_overlay_set_child (GTK_OVERLAY (overlay), GTK_WIDGET (scroll));
    gtk::on (view, "map",
             [scroll] (GtkWidget *widget)
               {
                 auto *layout = gtk_widget_create_pango_layout (widget, " ");
                 int height;
                 pango_layout_get_pixel_size (layout, nullptr, &height);
                 g_object_unref (layout);
                 gtk_scrolled_window_set_min_content_height (scroll, height);
                 gtk_scrolled_window_set_max_content_height (scroll, height);
               });
    auto *hint = gtk_label_new (_ ("leave unchanged"));
    gtk_widget_set_can_target (hint, false);
    gtk_label_set_ellipsize (GTK_LABEL (hint), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class (hint, "dim-label");
    gtk_overlay_add_overlay (GTK_OVERLAY (overlay), hint);
    gtk_grid_attach (grid, overlay, 1, row, 1, 1);
    auto *buffer = gtk_text_view_get_buffer (GTK_TEXT_VIEW (view));
    fields.emplace (key, field{ buffer, hint, label, overlay, {} });
    links.push_back (gtk::connect (
        buffer, "changed",
        [this, key]
          {
            if (loading)
              return;
            auto &f = fields.at (key);
            auto value = f.text ();
            gtk_label_set_text (GTK_LABEL (f.placeholder),
                                _ ("leave unchanged"));
            gtk_widget_set_visible (f.placeholder, f.mixed && value.empty ());
            if (value == f.original)
              patch.erase (key);
            else
              patch[key] = std::move (value);
            gtk_widget_set_sensitive (buttons, !patch.empty ());
          }));
    load (key, fields.at (key));
    bind_input (
        view,
        { .secondary =
              [weak = weak_from_this (), view, key] (pointer_sample)
            {
              if (auto s = weak.lock ())
                s->choices (view, key);
            },
          .key =
              [weak = weak_from_this ()] (guint key, GdkModifierType mods)
            {
              const bool enter
                  = key == GDK_KEY_Return || key == GDK_KEY_KP_Enter;
              if (mods != 0 || (!enter && key != GDK_KEY_Escape))
                return false;
              if (auto s = weak.lock ())
                s->finish (enter);
              return true;
            },
          .capture = true });
  }

  void
  custom ()
  {
    files::form form (d.window (), _ ("metadata field"));
    auto *input = files::text (form.body, _ ("key"), {});
    form.accept (
        _ ("add"),
        [weak = weak_from_this (), input]
          {
            if (auto s = weak.lock ())
              {
                const auto name = files::read (input);
                if (name.empty ())
                  throw std::invalid_argument (_ ("missing metadata key"));
                save_setting (s->d.store (), "metadata_fields", name, name);
                s->update ();
                s->d.changed ();
              }
          });
  }

  void
  build ()
  {
    listener = d.events ().subscribe (
        [weak = weak_from_this ()] (const edit_event &event)
          {
            if (std::holds_alternative<catalog_change> (event))
              if (auto s = weak.lock ())
                s->dirty = true;
          });
    gtk_widget_set_margin_start (GTK_WIDGET (box), 10);
    gtk_widget_set_margin_end (GTK_WIDGET (box), 10);
    gtk_widget_set_margin_top (GTK_WIDGET (box), 4);
    gtk_grid_set_column_spacing (grid, 10);
    gtk_grid_set_row_spacing (grid, 6);
    gtk_box_append (box, GTK_WIDGET (grid));
    auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2));
    gtk_box_append (box, GTK_WIDGET (row));
    gtk_box_append (row, buttons);
    gtk_widget_set_hexpand (buttons, true);
    gtk_box_set_homogeneous (GTK_BOX (buttons), true);
    files::button (GTK_BOX (buttons), _ ("apply"),
                   [weak = weak_from_this ()]
                     {
                       if (auto s = weak.lock ())
                         s->finish (true);
                     });
    files::button (GTK_BOX (buttons), _ ("cancel"),
                   [weak = weak_from_this ()]
                     {
                       if (auto s = weak.lock ())
                         s->finish (false);
                     });
    auto *plus = files::button (row, "+",
                                [weak = weak_from_this ()]
                                  {
                                    if (auto s = weak.lock ())
                                      s->custom ();
                                  });
    gtk_widget_set_tooltip_text (plus, _ ("add metadata field"));
  }
};
}

std::map<std::string, metadata_fields>
metadata_presets (catalog_store &store)
{
  auto values = saved_settings (store, "metadata");
  values.merge (_rights ());
  std::map<std::string, metadata_fields> presets;
  for (const auto &[name, text] : values)
    presets.emplace (name, decode_metadata (text));
  return presets;
}

panel_instance
metadata (desk &d)
{
  auto s = std::make_shared<editor> (d);
  s->build ();
  return { GTK_WIDGET (s->box),
           s,
           [s] { s->update (); },
           [s] { s->reset (); },
           { "metadata", [s] { return s->capture (); },
             [s] (const std::string &text) { s->apply (text); },
             _rights () } };
}
}
