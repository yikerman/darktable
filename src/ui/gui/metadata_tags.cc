/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/metadata_tags.hpp"
#include "codecs/variable_fields.h"
#include "session/jobs/export_batch.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/panels/variables.hpp"

#include <glib/gi18n.h>

namespace dt
{
namespace labels
{
void
bind_row_move (GtkWidget *row, GtkWidget *container,
               std::function<bool (GtkWidget *, double)> receive)
{
  auto *source = gtk_drag_source_new ();
  gtk_drag_source_set_actions (source, GDK_ACTION_MOVE);
  gtk::on (source, "prepare",
           [row]
             {
               return gtk::owned<GdkContentProvider> (
                   gdk_content_provider_new_typed (GTK_TYPE_WIDGET, row));
             });
  gtk::on (source, "drag-begin",
           [row, container] (GtkDragSource *drag)
             {
               gtk::attach<gtk::weak<GtkDragSource>> (container, drag);
               g_autoptr (GdkPaintable) icon = gtk_widget_paintable_new (row);
               gtk_drag_source_set_icon (drag, icon, 0, 0);
             });
  gtk::on (source, "drag-end",
           [owner = gtk::weak<GtkWidget> (container)]
             {
               if (owner)
                 gtk::detach<gtk::weak<GtkDragSource>> (owner.get ());
             });
  gtk_widget_add_controller (row, GTK_EVENT_CONTROLLER (source));
  auto *target = gtk_drop_target_new (GTK_TYPE_WIDGET, GDK_ACTION_MOVE);
  gtk::on (target, "drop",
           [row, container, receive = std::move (receive)] (
               GtkDropTarget *, const GValue *value, double, double y)
             {
               auto *from = GTK_WIDGET (g_value_get_object (value));
               auto *active
                   = gtk::attached<gtk::weak<GtkDragSource>> (container);
               return active && *active
                      && gtk_widget_is_ancestor (from, container)
                      && gtk_widget_get_mapped (row) && receive (from, y);
             });
  gtk_widget_add_controller (row, GTK_EVENT_CONTROLLER (target));
}

namespace
{
const char *
_group (bool editor)
{
  return editor ? "plugins/lighttable/metadata"
                : "plugins/lighttable/metadata_view";
}

field_list
_saved (const settings_store &settings, bool editor)
{
  return parse_fields (settings.text (_group (editor), "fields", "[]"));
}

std::string
_encode (const field_list &fields)
{
  GVariantBuilder builder;
  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(ssbb)"));
  for (const auto &field : fields)
    g_variant_builder_add (&builder, "(ssbb)", field.key.c_str (),
                           field.label.c_str (), field.visible,
                           field.is_private);
  g_autoptr (GVariant) data
      = g_variant_ref_sink (g_variant_builder_end (&builder));
  g_autofree char *text = g_variant_print (data, false);
  return text;
}

void
_save (desk &d, bool editor, const field_list &fields)
{
  d.change_settings (
      [&] (settings_store &settings)
        { settings.set_text (_group (editor), "fields", _encode (fields)); });
  if (editor)
    update_variables (d, editor_fields (d));
}

field_list
_defaults (desk &d)
{
  field_list fields{ { "title", _ ("title") },
                     { "description", _ ("description") },
                     { "creator", _ ("creator") },
                     { "publisher", _ ("publisher") },
                     { "rights", _ ("rights") },
                     { "notes", _ ("notes") },
                     { "version_name", _ ("version name") },
                     { "preserved_filename", _ ("preserved filename") } };
  for (const auto &[key, label] :
       saved_settings (d.store (), "metadata_fields"))
    if (std::ranges::find (fields, key, &metadata_field::key) == fields.end ())
      fields.push_back ({ key, label });
  return fields;
}

struct controls
{
  std::string key;
  GtkCheckButton *visible;
  GtkEntry *name = nullptr;
  GtkCheckButton *privacy = nullptr;
};
}

field_list
ordered_fields (const settings_store &settings, bool editor, field_list fields)
{
  auto pos = fields.begin ();
  for (const auto &item : _saved (settings, editor))
    {
      const auto found = std::ranges::find (pos, fields.end (), item.key,
                                            &metadata_field::key);
      if (found == fields.end ())
        continue;
      std::rotate (pos, found, found + 1);
      pos->visible = item.visible;
      pos->is_private = item.is_private;
      if (!item.label.empty ())
        pos->label = item.label;
      ++pos;
    }
  return fields;
}

field_list
editor_fields (desk &d)
{
  return ordered_fields (d.settings (), true, _defaults (d));
}

void
update_variables (desk &d, const field_list &fields)
{
  std::vector<const char *> names;
  for (const auto &field : fields)
    {
      const char *name = field.key.c_str ();
      for (const auto &v : variable_fields)
        if (v.xmp () && v.key == field.key)
          {
            name = v.name;
            break;
          }
      // image_id is internal even if a user registers its key (568e41788a
      // src/common/database.c:3245,3262)
      const std::string_view key = name;
      if (key.starts_with ("Xmp.") && key.size () > 4
          && key != "Xmp.darktable.image_id"
          && key.find_first_not_of (variable_name_chars) == key.npos
          && !std::ranges::contains (names, key))
        names.push_back (name);
    }
  names.push_back (nullptr);
  auto *list = metadata_variables (d.window ());
  gtk_string_list_splice (
      list, 0, g_list_model_get_n_items (G_LIST_MODEL (list)), names.data ());
}

void
filter_metadata (const settings_store &settings, export_settings &output)
{
  filter_metadata (_saved (settings, true), output);
}

panel_presets
information_presets (desk &d)
{
  return { "metadata_view",
           [&d]
             {
               auto fields = ordered_fields (d.settings (), false,
                                             information_fields (d));
               for (auto &field : fields)
                 field.label.clear ();
               return _encode (fields);
             },
           [&d] (const std::string &text)
             { _save (d, false, parse_fields (text)); } };
}

void
metadata_preferences (desk &d, bool editor)
{
  files::form dialog (d.window (), _ ("metadata settings"));
  const auto defaults = editor ? _defaults (d) : information_fields (d);
  auto *rows = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_box_append (dialog.body, GTK_WIDGET (rows));
  auto fill = [rows, editor] (const field_list &fields)
    {
      while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (rows)))
        gtk_box_remove (rows, child);
      for (const auto &field : fields)
        {
          auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8));
          gtk_widget_set_name (GTK_WIDGET (row), field.key.c_str ());
          gtk_box_append (rows, GTK_WIDGET (row));
          auto *handle = gtk_label_new (editor ? field.key.c_str ()
                                               : field.label.c_str ());
          gtk_label_set_xalign (GTK_LABEL (handle), 0);
          gtk_label_set_ellipsize (GTK_LABEL (handle), PANGO_ELLIPSIZE_END);
          gtk_widget_set_hexpand (handle, true);
          gtk_widget_set_tooltip_text (handle, _ ("drag to reorder"));
          gtk_box_append (row, handle);
          GtkEntry *name = nullptr;
          if (editor)
            {
              name = GTK_ENTRY (gtk_entry_new ());
              gtk_editable_set_text (GTK_EDITABLE (name),
                                     field.label.c_str ());
              gtk_accessible_update_property (GTK_ACCESSIBLE (name),
                                              GTK_ACCESSIBLE_PROPERTY_LABEL,
                                              _ ("display name"), -1);
              gtk_box_append (row, GTK_WIDGET (name));
            }
          auto *visible = files::toggle (row, _ ("visible"), field.visible);
          auto *privacy
              = editor ? files::toggle (row, _ ("private"), field.is_private)
                       : nullptr;
          gtk::attach<controls> (row, field.key, visible, name, privacy);
          bind_row_move (GTK_WIDGET (row), GTK_WIDGET (rows),
                         [row, rows] (GtkWidget *source, double y)
                           {
                             auto *target = GTK_WIDGET (row);
                             if (source == target)
                               return false;
                             if (y < gtk_widget_get_height (target) * .5)
                               target = gtk_widget_get_prev_sibling (target);
                             if (target != source)
                               gtk_box_reorder_child_after (rows, source,
                                                            target);
                             return true;
                           });
        }
    };
  fill (ordered_fields (d.settings (), editor, defaults));
  if (!editor)
    files::button (dialog.buttons, _ ("default"),
                   [fill, defaults] { fill (defaults); });
  dialog.accept (
      _ ("save"),
      [&d, editor, rows, defaults]
        {
          field_list fields;
          for (auto *row = gtk_widget_get_first_child (GTK_WIDGET (rows)); row;
               row = gtk_widget_get_next_sibling (row))
            {
              const auto &c = *gtk::attached<controls> (row);
              const auto initial
                  = std::ranges::find (defaults, c.key, &metadata_field::key);
              auto name = c.name ? files::read (c.name) : "";
              if (name == initial->label)
                name.clear ();
              fields.push_back ({ c.key, std::move (name),
                                  files::read (c.visible),
                                  c.privacy && files::read (c.privacy) });
            }
          // custom keys belong to one catalog, privacy survives switching
          // catalogs
          for (const auto &field : _saved (d.settings (), editor))
            if (std::ranges::find (defaults, field.key, &metadata_field::key)
                == defaults.end ())
              fields.push_back (field);
          _save (d, editor, fields);
        });
}

const setting<bool> omit_hierarchy{ "tagging", "omit_tag_hierarchy",
                                    N_ ("omit hierarchy in simple tag lists"),
                                    false };
const setting<bool> ask_delete{ "plugins/lighttable/tagging",
                                "ask_before_delete_tag",
                                N_ ("ask before deleting a tag"), true };
const setting<bool> pretty_location{ "plugins/lighttable/metadata_view",
                                     "pretty_location",
                                     N_ ("pretty print the image location"),
                                     true };
}

namespace parts
{
extern const part metadata{
  .panels
  = { { .name = "metadata",
        .label = N_ ("metadata editor"),
        .views = { "lighttable", "tethering" },
        .side = panel_side::right,
        .position = 30,
        .build = labels::metadata,
        .expanded = false,
        .resettable = true,
        .help = "module-reference/utility-modules/shared/metadata-editor/",
        .preferences
        = [] (desk &d) { labels::metadata_preferences (d, true); } },
      { .name = "tagging",
        .label = N_ ("tagging"),
        .views = { "lighttable", "darkroom", "map", "tethering" },
        .side = panel_side::right,
        .position = 35,
        .build = labels::tagging,
        .expanded = false,
        .resettable = true,
        .help = "module-reference/utility-modules/shared/tagging/",
        .preferences = labels::tag_preferences },
      { .name = "metadata_view",
        .label = N_ ("image information"),
        .views = {},
        .side = panel_side::left,
        .position = 299,
        .build = labels::information,
        .expanded = false,
        .resettable = true,
        .help = "module-reference/utility-modules/shared/image-information/",
        .preferences
        = [] (desk &d) { labels::metadata_preferences (d, false); } } },
  .actions = { { "tagging/tag",
                 N_ ("tag"),
                 labels::tag,
                 { "lighttable", "darkroom", "map", "tethering" },
                 { { GDK_KEY_t, GDK_CONTROL_MASK } } },
               { "tagging/redo last tag",
                 N_ ("redo last tag"),
                 labels::repeat_tag,
                 { "lighttable", "darkroom", "map", "tethering" },
                 { { GDK_KEY_t, GDK_ALT_MASK } } } },
  .settings = { { "tagging",
                  N_ ("tagging and metadata"),
                  { &labels::omit_hierarchy, &labels::ask_delete,
                    &labels::pretty_location } } },
  .start = [] (desk &d) -> std::shared_ptr<void>
    {
      labels::update_variables (d, labels::editor_fields (d));
      return {};
    }
};
}
}
