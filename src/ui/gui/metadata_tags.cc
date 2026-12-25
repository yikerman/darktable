/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/metadata_tags.hpp"
#include "catalog/library.h"
#include "ui/gui/desktop/dialogs.h"

#include <algorithm>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
namespace
{
using action = std::function<void ()>;
using edit_record = std::variant<facts_change, style_change>;

GtkWidget *
_button (GtkBox *box, const char *label, action run)
{
  auto *button = gtk_button_new_with_label (label);
  gtk_label_set_ellipsize (
      GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button))),
      PANGO_ELLIPSIZE_END);
  gtk_widget_set_tooltip_text (button, label);
  gtk_widget_set_hexpand (button, true);
  g_signal_connect_data (
      button, "clicked",
      G_CALLBACK (+[] (GtkButton *, action *run)
                    {
                      auto invoke = *run;
                      invoke ();
                    }),
      new action (std::move (run)), [] (gpointer p, GClosure *)
        { delete static_cast<action *> (p); }, G_CONNECT_DEFAULT);
  gtk_box_append (box, button);
  return button;
}

GtkBox *
_row (GtkBox *box)
{
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_box_append (box, row);
  return GTK_BOX (row);
}

GtkLabel *
_label (GtkBox *box)
{
  auto *label = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_xalign (label, 0);
  gtk_label_set_wrap (label, true);
  gtk_label_set_wrap_mode (label, PANGO_WRAP_WORD_CHAR);
  gtk_label_set_max_width_chars (label, 32);
  gtk_box_append (box, GTK_WIDGET (label));
  return label;
}

constexpr char key[] = "dt-metadata";
struct panel : std::enable_shared_from_this<panel>
{
  catalog_store &store;
  edit_events &events;
  browse_session &browse;
  std::function<void (std::string)> report;
  edit_events::subscription listener;
  GtkWidget *root = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  GtkBox *controls = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  GtkBox *form = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  GtkBox *suggestions = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  GtkEntry *entry = GTK_ENTRY (gtk_entry_new ());
  GtkLabel *summary, *heading, *feedback;
  GtkWidget *versions, *apply, *undo, *paste;
  GtkDropDown *field, *styles;
  std::optional<catalog_tag> parent;
  std::shared_ptr<const edit_style> copied;
  std::function<void (std::string)> submit;
  std::vector<edit_record> history;
  bool mapped = false, busy = false, tagging = false;

  panel (catalog_store &store, edit_events &events, browse_session &browse,
         std::function<void (std::string)> report)
      : store (store), events (events), browse (browse),
        report (std::move (report))
  {
  }

  void
  message (std::string value)
  {
    if (!mapped)
      return;
    if (report)
      report (std::move (value));
    else
      gtk_label_set_text (feedback, value.c_str ());
  }

  action
  run (std::function<void (panel &)> callback)
  {
    return [weak = weak_from_this (), callback = std::move (callback)]
      {
        auto self = weak.lock ();
        if (!self || !self->mapped || self->busy)
          return;
        self->busy = true;
        try
          {
            callback (*self);
          }
        catch (const std::exception &error)
          {
            self->message (error.what ());
          }
        self->busy = false;
      };
  }

  browse_targets
  targets ()
  {
    auto ids = browse.freeze ();
    if (ids.versions.empty ())
      throw std::invalid_argument (_ ("select a photograph"));
    return ids;
  }

  version_id
  single ()
  {
    const auto ids = browse.freeze (false);
    if (ids.versions.size () != 1)
      throw std::invalid_argument (_ ("select one version"));
    return ids.versions.front ();
  }

  void
  refresh ()
  {
    if (!mapped || submit)
      return;
    const auto ids = browse.freeze ();
    std::string text;
    if (ids.versions.size () == 1)
      {
        const auto item = read_item (store, ids.versions.front ());
        text = std::string (_ ("version")) + " "
               + std::to_string (item.version.id.value);
        for (const auto &name : { "version_name", "title" })
          if (auto it = item.facts.metadata.find (name);
              it != item.facts.metadata.end ())
            text += "\n" + it->second;
        if (auto camera = item.source_metadata.find ("model");
            camera != item.source_metadata.end ())
          text += "\n" + camera->second;
        if (!item.facts.tags.empty ())
          {
            text += "\n";
            for (const auto &tag : item.facts.tags)
              {
                if (tag != *item.facts.tags.begin ())
                  text += ", ";
                text += tag;
              }
          }
      }
    else if (ids.versions.empty ())
      text = _ ("no photographs selected");
    else
      text = std::to_string (ids.versions.size ()) + " "
             + _ ("versions selected");
    gtk_label_set_text (summary, text.c_str ());
    gtk_widget_set_sensitive (GTK_WIDGET (controls), !ids.versions.empty ());
    gtk_widget_set_sensitive (versions,
                              browse.freeze (false).versions.size () == 1);
    gtk_widget_set_sensitive (undo, !history.empty ());
    gtk_widget_set_sensitive (paste, bool (copied));
  }

  void
  record (facts_change change)
  {
    if (!change.versions.empty () || !change.sources.empty ())
      history.emplace_back (std::move (change));
  }

  void
  revert ()
  {
    if (history.empty ())
      return;
    const bool ok = std::visit (
        [&] (const auto &change)
          {
            if constexpr (std::is_same_v<std::decay_t<decltype (change)>,
                                         style_change>)
              return undo_style (store, events, change);
            else
              return undo_facts (store, events, change);
          },
        history.back ());
    if (ok)
      history.pop_back ();
    else
      message (_ ("the selection changed elsewhere"));
    refresh ();
  }

  void
  suggest ()
  {
    while (auto *item = gtk_widget_get_first_child (GTK_WIDGET (suggestions)))
      gtk_box_remove (suggestions, item);
    if (!tagging || parent)
      return;
    const std::string typed = gtk_editable_get_text (GTK_EDITABLE (entry));
    for (const auto &tag : suggest_tags (store, typed))
      {
        auto *row = _row (suggestions);
        _button (row, tag.name.c_str (),
                 run (
                     [name = tag.name] (panel &p)
                       {
                         gtk_editable_set_text (GTK_EDITABLE (p.entry),
                                                name.c_str ());
                         gtk_widget_grab_focus (GTK_WIDGET (p.entry));
                       }));
        _button (row, _ ("child"),
                 run (
                     [tag] (panel &p)
                       {
                         p.parent = tag;
                         const auto title
                             = std::string (_ ("child of")) + " " + tag.name;
                         gtk_label_set_text (p.heading, title.c_str ());
                         gtk_editable_set_text (GTK_EDITABLE (p.entry), "");
                         p.suggest ();
                         gtk_widget_grab_focus (GTK_WIDGET (p.entry));
                       }));
      }
  }

  void
  close_form ()
  {
    submit = {};
    parent.reset ();
    tagging = false;
    gtk_widget_set_visible (GTK_WIDGET (form), false);
    gtk_widget_set_visible (GTK_WIDGET (controls), true);
    gtk_widget_set_visible (undo, true);
    if (!mapped)
      return;
    refresh ();
    gtk_widget_child_focus (GTK_WIDGET (controls), GTK_DIR_TAB_FORWARD);
  }

  void
  commit ()
  {
    if (!submit || !gtk_widget_get_sensitive (apply))
      return;
    // a commit can synchronously close the host and detach the form
    const auto finish = submit;
    finish (gtk_editable_get_text (GTK_EDITABLE (entry)));
    if (mapped)
      close_form ();
  }

  void
  prompt (const char *label, std::string value,
          std::function<void (std::string)> finish, bool mixed = false)
  {
    gtk_label_set_text (heading, label);
    gtk_accessible_update_property (GTK_ACCESSIBLE (entry),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
    gtk_editable_set_text (GTK_EDITABLE (entry), value.c_str ());
    gtk_entry_set_placeholder_text (entry,
                                    mixed ? _ ("multiple values") : nullptr);
    gtk_widget_set_sensitive (apply, !mixed);
    submit = std::move (finish);
    gtk_widget_set_visible (GTK_WIDGET (controls), false);
    gtk_widget_set_visible (undo, false);
    gtk_widget_set_visible (GTK_WIDGET (form), true);
    gtk_widget_grab_focus (GTK_WIDGET (entry));
    gtk_editable_select_region (GTK_EDITABLE (entry), 0, -1);
    suggest ();
  }

  void
  tag (bool add)
  {
    const auto selected = targets ();
    tagging = add;
    prompt (add ? _ ("add tag") : _ ("remove tag"), {},
            [this, selected, add] (std::string name)
              {
                if (name.empty ())
                  throw std::invalid_argument (_ ("enter a tag name"));
                if (add)
                  record (attach_tag (store, events, selected.versions, name,
                                      parent));
                else
                  record (change_facts (store, events, selected.versions,
                                        { .tags = { { name, false } } }));
              });
  }

  void
  metadata (std::string name, const char *label, browse_targets selected)
  {
    bool mixed = false;
    std::optional<std::string> common;
    for (auto id : selected.versions)
      {
        auto facts = read_facts (store, id);
        const auto &value = facts.metadata[name];
        if (common && *common != value)
          {
            mixed = true;
            break;
          }
        common = value;
      }
    prompt (
        label, mixed ? "" : common.value_or (""),
        [this, name, selected] (std::string value)
          {
            facts_patch patch;
            if (value.empty ())
              patch.metadata[name] = std::nullopt;
            else
              patch.metadata[name] = std::move (value);
            record (change_facts (store, events, selected.versions, patch));
          },
        mixed);
  }

  std::shared_ptr<const edit_style>
  copy_edits ()
  {
    const auto version = find_version (store, single ());
    if (!version || !version->head)
      throw std::invalid_argument (_ ("save the edit first"));
    auto owned = load_owned_revision (store, *version->head);
    edit body = *owned.root;
    // the destination retains its own sensor setup
    auto sensor = std::ranges::find_if (
        body.stack, [] (const instance &item)
          { return std::holds_alternative<demosaic> (item.params); });
    if (sensor != body.stack.end ())
      body.stack.erase (body.stack.begin (), sensor + 1);
    if (body.stack.empty ())
      throw std::invalid_argument (_ ("no edits to copy"));
    return std::make_shared<const edit_style> (std::move (body),
                                               std::move (owned.resources));
  }

  void
  create_style ()
  {
    prompt (_ ("style name"), {},
            [this, snapshot = copy_edits ()] (std::string name)
              {
                save_style (store, name, snapshot->fragment,
                            snapshot->resources);
                events.publish (catalog_change{});
                if (mapped)
                  load_styles ();
              });
  }

  void
  load_styles ()
  {
    auto *items = gtk_string_list_new (nullptr);
    for (const auto &name : style_names (store))
      gtk_string_list_append (items, name.c_str ());
    gtk_drop_down_set_model (styles, G_LIST_MODEL (items));
    g_object_unref (items);
  }

  void
  confirm (const std::string &question,
           std::shared_ptr<const edit_style> style)
  {
    auto frozen = freeze_style_targets (store, targets ());
    ask (root, question.c_str (),
         { { _ ("apply"),
             run (
                 [style, frozen] (panel &p)
                   {
                     auto change
                         = apply_style (p.store, p.events, frozen, *style);
                     if (!change)
                       throw std::invalid_argument (
                           _ ("an edit changed before the style was applied"));
                     p.history.emplace_back (std::move (*change));
                     p.refresh ();
                   }) } });
  }

  void
  style ()
  {
    auto *option = gtk_drop_down_get_selected_item (styles);
    if (!option)
      throw std::invalid_argument (_ ("choose a style"));
    const std::string name
        = gtk_string_object_get_string (GTK_STRING_OBJECT (option));
    confirm (std::string (_ ("apply style")) + " " + name + "?",
             std::make_shared<const edit_style> (load_style (store, name)));
  }

  void
  mount ()
  {
    auto *box = GTK_BOX (root);
    gtk_widget_set_size_request (root, 214, -1);
    summary = _label (box);
    gtk_box_append (box, GTK_WIDGET (controls));
    auto *tags = _row (controls);
    _button (tags, _ ("add tag"), run ([] (panel &p) { p.tag (true); }));
    _button (tags, _ ("remove tag"), run ([] (panel &p) { p.tag (false); }));

    auto *metadata = _row (controls);
    const char *titles[]{ _ ("title"), _ ("description"), _ ("artist"),
                          _ ("copyright"), nullptr };
    field = GTK_DROP_DOWN (gtk_drop_down_new_from_strings (titles));
    gtk_accessible_update_property (GTK_ACCESSIBLE (field),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    _ ("metadata"), -1);
    gtk_box_append (metadata, GTK_WIDGET (field));
    _button (metadata, _ ("edit"),
             run (
                 [] (panel &p)
                   {
                     constexpr const char *names[]{ "title", "description",
                                                    "artist", "copyright" };
                     const auto index = gtk_drop_down_get_selected (p.field);
                     p.metadata (names[index], _ (names[index]), p.targets ());
                   }));

    styles = GTK_DROP_DOWN (gtk_drop_down_new (nullptr, nullptr));
    gtk_accessible_update_property (GTK_ACCESSIBLE (styles),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("style"),
                                    -1);
    gtk_box_append (controls, GTK_WIDGET (styles));
    auto *style_row = _row (controls);
    _button (style_row, _ ("apply style"),
             run ([] (panel &p) { p.style (); }));
    _button (style_row, _ ("create style"),
             run ([] (panel &p) { p.create_style (); }));

    auto *edits = _row (controls);
    _button (edits, _ ("copy edits"),
             run (
                 [] (panel &p)
                   {
                     p.copied = p.copy_edits ();
                     p.refresh ();
                   }));
    paste
        = _button (edits, _ ("paste edits"),
                   run (
                       [] (panel &p)
                         {
                           if (p.copied)
                             p.confirm (_ ("append copied edits?"), p.copied);
                         }));

    auto *versions_row = _row (controls);
    versions = GTK_WIDGET (versions_row);
    _button (versions_row, _ ("duplicate"),
             run (
                 [] (panel &p)
                   {
                     duplicate_version (p.store, p.events, p.single ());
                     p.refresh ();
                   }));
    _button (versions_row, _ ("rename"),
             run (
                 [] (panel &p)
                   {
                     p.metadata ("version_name", _ ("version name"),
                                 { p.browse.generation (), { p.single () } });
                   }));
    _button (
        versions_row, _ ("remove"),
        run (
            [] (panel &p)
              {
                const auto id = p.single ();
                ask (p.root, _ ("remove this version from the catalog?"),
                     { { _ ("remove"),
                         p.run (
                             [id] (panel &s)
                               {
                                 if (!remove_version (s.store, s.events, id))
                                   throw std::invalid_argument (
                                       _ ("version is unavailable"));
                                 s.refresh ();
                               }) } });
              }));

    undo = _button (box, _ ("undo catalog change"),
                    run ([] (panel &p) { p.revert (); }));
    gtk_box_append (box, GTK_WIDGET (form));
    gtk_widget_set_visible (GTK_WIDGET (form), false);
    heading = _label (form);
    gtk_box_append (form, GTK_WIDGET (entry));
    auto *buttons = _row (form);
    _button (buttons, _ ("cancel"), run ([] (panel &p) { p.close_form (); }));
    apply
        = _button (buttons, _ ("apply"), run ([] (panel &p) { p.commit (); }));
    gtk_box_append (form, GTK_WIDGET (suggestions));
    feedback = _label (box);

    g_signal_connect_object (entry, "activate",
                             G_CALLBACK (+[] (GtkEntry *, GtkWidget *root)
                                           {
                                             auto &s = _get (root);
                                             s.run ([] (panel &p)
                                                      { p.commit (); }) ();
                                           }),
                             root, G_CONNECT_DEFAULT);
    g_signal_connect_object (
        entry, "changed",
        G_CALLBACK (+[] (GtkEditable *, GtkWidget *root)
                      {
                        auto &s = _get (root);
                        gtk_widget_set_sensitive (s.apply, true);
                        s.run ([] (panel &p) { p.suggest (); }) ();
                      }),
        root, G_CONNECT_DEFAULT);
    auto *keys = gtk_event_controller_key_new ();
    g_signal_connect_object (
        keys, "key-pressed",
        G_CALLBACK (+[] (GtkEventControllerKey *, guint keyval, guint,
                         GdkModifierType, GtkWidget *root) -> gboolean
                      {
                        if (keyval != GDK_KEY_Escape)
                          return false;
                        _get (root).run ([] (panel &p)
                                           { p.close_form (); }) ();
                        return true;
                      }),
        root, G_CONNECT_DEFAULT);
    gtk_widget_add_controller (GTK_WIDGET (form), keys);
    g_signal_connect (root, "map",
                      G_CALLBACK (+[] (GtkWidget *root, gpointer)
                                    {
                                      auto &s = _get (root);
                                      s.mapped = true;
                                      s.run (
                                          [] (panel &p)
                                            {
                                              p.load_styles ();
                                              p.refresh ();
                                            }) ();
                                    }),
                      nullptr);
    g_signal_connect (root, "unmap",
                      G_CALLBACK (+[] (GtkWidget *root, gpointer)
                                    {
                                      auto &s = _get (root);
                                      s.mapped = false;
                                      s.close_form ();
                                    }),
                      nullptr);
    listener = events.subscribe (
        [weak = weak_from_this ()] (const edit_event &event)
          {
            if (std::holds_alternative<live_edit> (event))
              return;
            if (auto s = weak.lock ())
              s->run ([] (panel &p) { p.refresh (); }) ();
          });
  }

  static panel &
  _get (GtkWidget *root)
  {
    return **static_cast<std::shared_ptr<panel> *> (
        g_object_get_data (G_OBJECT (root), key));
  }
};
}

GtkWidget *
metadata_panel (catalog_store &store, edit_events &events,
                browse_session &browse,
                std::function<void (std::string)> report)
{
  auto s = std::make_shared<panel> (store, events, browse, std::move (report));
  g_object_set_data_full (
      G_OBJECT (s->root), key, new std::shared_ptr<panel> (s),
      [] (gpointer data)
        { delete static_cast<std::shared_ptr<panel> *> (data); });
  s->mount ();
  return s->root;
}

void
refresh_metadata (GtkWidget *widget)
{
  panel::_get (widget).run ([] (panel &p) { p.refresh (); }) ();
}
}
