/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"

#include <charconv>
#include <glib/gi18n.h>

namespace dt
{
namespace ingest
{
namespace
{
const setting<bool> ignore_rating{ "ui_last", "ignore_exif_rating",
                                   N_ ("ignore EXIF rating") };
const setting<int> rating{
  "ui_last", "import_initial_rating", N_ ("initial rating"), 1, 0, 5
};
const setting<bool> apply{ "ui_last", "import_apply_metadata",
                           N_ ("apply metadata") };
const setting<bool> embedded_tags{ "ui_last", "import_last_tags_imported",
                                   N_ ("import tags from XMP"), true };
const setting<std::string> tags{ "ui_last", "import_last_tags", N_ ("tags") };
const setting<std::string> fields{ "ui_last", "import_fields", N_ ("metadata"),
                                   "{}" };
const setting<bool> parameters{ "ui_last", "expander_import",
                                N_ ("parameters") };

const std::vector<any_setting> controls{
  &ignore_rating, &rating,   &apply, &embedded_tags, &tags,      &fields,
  &recursive,     &raw_only, &base,  &folder,        &keep_name, &filename
};

std::string
_capture (const settings_store &settings)
{
  metadata_fields result;
  for (const auto &control : controls)
    std::visit (
        [&] (auto *s)
          {
            const auto value = settings.get (*s);
            if constexpr (std::is_same_v<decltype (value), const std::string>)
              result.emplace (s->key, value);
            else
              result.emplace (s->key, std::to_string (value));
          },
        control);
  return labels::encode_metadata (result);
}

void
_restore (desk &d, const std::string &text)
{
  const auto values
      = text.empty () ? metadata_fields{} : labels::decode_metadata (text);
  d.change_settings (
      [&] (settings_store &store)
        {
          for (const auto &control : controls)
            std::visit (
                [&]<typename T> (const setting<T> *s)
                  {
                    T value = s->initial;
                    if (auto it = values.find (s->key); it != values.end ())
                      {
                        const auto &raw = it->second;
                        if constexpr (std::is_same_v<T, std::string>)
                          {
                            if (s == &fields)
                              labels::decode_metadata (raw);
                            value = raw;
                          }
                        else
                          {
                            int n = 0;
                            const auto end = raw.data () + raw.size ();
                            const auto converted
                                = std::from_chars (raw.data (), end, n);
                            if (converted.ptr != end
                                || converted.ec != std::errc{}
                                || (std::is_same_v<T, bool> && n != 0
                                    && n != 1))
                              throw std::invalid_argument (
                                  _ ("invalid import preset"));
                            value = n;
                          }
                      }
                    store.set (*s, value);
                  },
                control);
        });
}

struct parameters_panel
{
  desk &d;
  GtkBox *box;
  std::shared_ptr<void> actions;
  gtk::connections links{};
  labels::field_list layout{};
  std::map<std::string, metadata_fields> metadata{};
  std::map<std::string, std::vector<std::string>> keywords{};
  std::string saved{};

  void
  remember (const auto &key, auto value)
  {
    d.settings ().set (key, std::move (value));
    saved = _capture (d.settings ());
  }

  void
  update ()
  {
    auto next = labels::editor_fields (d);
    auto maps = labels::metadata_presets (d.store ());
    auto lists = labels::tag_presets (d.store ());
    auto &store = d.settings ();
    const auto current = _capture (store);
    if (layout == next && maps == metadata && lists == keywords
        && current == saved)
      return;
    layout = std::move (next);
    metadata = std::move (maps);
    keywords = std::move (lists);
    saved = current;
    links.clear ();
    while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (box)))
      gtk_box_remove (box, child);

    using namespace files;
    auto toggle_setting = [&] (GtkBox *parent, const setting<bool> &value)
      {
        auto *control = toggle (parent, _ (value.label), store.get (value));
        links.push_back (gtk::connect (
            control, "toggled", [this, &value] (GtkCheckButton *button)
              { remember (value, read (button)); }));
        return control;
      };
    toggle_setting (box, ignore_rating);
    auto *stars = number (box, _ (rating.label), rating.minimum,
                          rating.maximum, store.get (rating));
    links.push_back (gtk::connect (stars, "value-changed",
                                   [this] (GtkSpinButton *w)
                                     { remember (rating, read (w)); }));
    auto *enable = toggle_setting (box, apply);
    auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
    gtk_box_append (box, GTK_WIDGET (body));
    const auto override_field = [enable] (auto *editor)
      {
        auto *row = gtk_widget_get_parent (GTK_WIDGET (editor));
        for (auto *control :
             { gtk_widget_get_first_child (row), GTK_WIDGET (editor) })
          g_object_bind_property (enable, "active", control, "sensitive",
                                  G_BINDING_SYNC_CREATE);
        return editor;
      };

    auto values = labels::decode_metadata (store.get (fields));
    std::map<std::string, GtkEntry *> entries;
    const auto presets = [&] (const char *title, const auto &list)
      {
        std::vector<const char *> names{ _ ("none") };
        for (const auto &[name, value] : list)
          names.push_back (name.c_str ());
        return override_field (choice (body, title, names, 0));
      };
    auto *pick = presets (_ ("metadata presets"), metadata);
    for (const auto &field : layout)
      if (field.visible)
        {
          auto *input = override_field (
              text (body, field.label.c_str (), values[field.key]));
          auto *row = GTK_BOX (gtk_widget_get_parent (GTK_WIDGET (input)));
          auto *allow
              = toggle (row, "", !values.contains ("exclude/" + field.key));
          gtk_widget_set_tooltip_text (GTK_WIDGET (allow),
                                       _ ("import this field from the image"));
          entries[field.key] = input;
          auto save = [this, &store, input, allow, key = field.key]
            {
              auto changes = labels::decode_metadata (store.get (fields));
              changes[key] = read (input);
              if (read (allow))
                changes.erase ("exclude/" + key);
              else
                changes["exclude/" + key] = "1";
              remember (fields, labels::encode_metadata (changes));
            };
          links.push_back (gtk::connect (input, "changed", save));
          links.push_back (gtk::connect (allow, "toggled", save));
        }
    links.push_back (gtk::connect (
        pick, "notify::selected",
        [this, entries] (GtkDropDown *w)
          {
            if (const auto i = read (w); i && i != GTK_INVALID_LIST_POSITION)
              for (const auto &[key, value] :
                   std::next (metadata.begin (), i - 1)->second)
                if (entries.contains (key))
                  gtk_editable_set_text (GTK_EDITABLE (entries.at (key)),
                                         value.c_str ());
          }));
    auto *tag_pick = presets (_ ("tag presets"), keywords);
    auto *entry
        = override_field (text (body, _ (tags.label), store.get (tags)));
    toggle_setting (body, embedded_tags);
    links.push_back (gtk::connect (entry, "changed", [this, entry]
                                     { remember (tags, read (entry)); }));
    links.push_back (gtk::connect (
        tag_pick, "notify::selected",
        [this, entry] (GtkDropDown *w)
          {
            if (const auto i = read (w); i && i != GTK_INVALID_LIST_POSITION)
              {
                const auto &words
                    = std::next (keywords.begin (), i - 1)->second;
                gtk_editable_set_text (
                    GTK_EDITABLE (entry),
                    labels::join_tags ({ words.begin (), words.end () })
                        .c_str ());
              }
          }));
  }
};
}

void
apply_parameters (const settings_store &settings, import_options &options)
{
  options.rating = { settings.get (rating), settings.get (ignore_rating) };
  options.recursive = settings.get (recursive);
  options.raw_only = settings.get (raw_only);
  options.import_tags = settings.get (embedded_tags);
  auto values = labels::decode_metadata (settings.get (fields));
  labels::field_list overrides;
  for (const auto &[key, value] : values)
    if (key.starts_with ("exclude/"))
      options.metadata.try_emplace (key.substr (8));
    else if (!value.empty ())
      overrides.push_back ({ key, {} });
  if (!settings.get (apply))
    return;
  for (const auto &field :
       labels::ordered_fields (settings, true, std::move (overrides)))
    if (field.visible)
      {
        auto &value = values.at (field.key);
        auto &target
            = value.contains ("$(") ? options.formulas : options.metadata;
        target[field.key] = std::move (value);
      }
  options.tags.insert_range (labels::split_tags (settings.get (tags)));
}
}

void
import_parameters (desk &d, panel_instance &panel)
{
  using namespace ingest;
  auto *box = GTK_BOX (panel.widget);
  files::compact (box, true);
  auto *body = files::group (box, _ (parameters.label),
                             d.settings ().get (parameters));
  auto *fold = GTK_EXPANDER (gtk_widget_get_last_child (panel.widget));
  auto state = std::make_shared<parameters_panel> (d, body, panel.owner);
  gtk::on (fold, "notify::expanded",
           [weak = std::weak_ptr (state)] (GtkExpander *control)
             {
               if (auto s = weak.lock ())
                 s->d.settings ().set (
                     parameters, bool (gtk_expander_get_expanded (control)));
             });
  panel.owner = state;
  panel.update = [state, update = panel.update]
    {
      update ();
      state->update ();
    };
  panel.reset = [&d] { _restore (d, {}); };
  panel.presets = { "import", [&d] { return _capture (d.settings ()); },
                    [&d] (const std::string &text) { _restore (d, text); } };
  state->update ();
}

void
show_import (desk &d, bool copy, local_files preselected)
{
  static const setting<bool> setup{ "ui_last", "setup_import_directory",
                                    N_ ("import base directory") };
  if (copy && !d.settings ().get (setup))
    {
      files::form dialog (d.window (), _ (setup.label));
      gtk_window_set_default_size (dialog.window, 580, 180);
      auto *message = gtk_label_new (
          _ ("before copying images to the darktable base directory make sure "
             "it is defined as you prefer.\n\ninspect darktable preferences "
             "-> import.\ncheck and possibly correct the 'base directory "
             "naming pattern'"));
      gtk_label_set_wrap (GTK_LABEL (message), true);
      gtk_box_append (dialog.body, message);
      gtk_button_set_label (GTK_BUTTON (gtk_widget_get_first_child (
                                GTK_WIDGET (dialog.buttons))),
                            _ ("come back & check"));
      dialog.accept (_ ("understood & done"),
                     [&d, preselected = std::move (preselected)]
                       {
                         d.settings ().set (setup, true);
                         ingest::browser (d, true, preselected);
                       });
      return;
    }
  ingest::browser (d, copy, std::move (preselected));
}
}
