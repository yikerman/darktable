/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/input.h"
#include "ui/gui/preferences_dialogs.hpp"

#include <glib/gi18n.h>

namespace dt::files
{
using action = std::function<void ()>;

void
clicked (GtkWidget *control, action run)
{
  g_signal_connect_data (
      control, "clicked",
      G_CALLBACK (+[] (GtkButton *, action *callback)
                    {
                      auto invoke = *callback;
                      invoke ();
                    }),
      new action (std::move (run)), [] (gpointer p, GClosure *)
        { delete static_cast<action *> (p); }, G_CONNECT_DEFAULT);
}

GtkWidget *
button (GtkBox *row, const char *label, action run)
{
  auto *control = gtk_button_new_with_label (label);
  clicked (control, std::move (run));
  gtk_box_append (row, control);
  return control;
}

form::form (GtkWindow *parent, const char *title)
{
  window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, title);
  gtk_window_set_transient_for (window, parent);
  gtk_window_set_destroy_with_parent (window, true);
  gtk_window_set_modal (window, true);
  gtk_window_set_default_size (window, 510, 570);
  auto *root = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 12));
  gtk_widget_set_margin_start (GTK_WIDGET (root), 18);
  gtk_widget_set_margin_end (GTK_WIDGET (root), 18);
  gtk_widget_set_margin_top (GTK_WIDGET (root), 12);
  gtk_widget_set_margin_bottom (GTK_WIDGET (root), 12);
  gtk_window_set_child (window, GTK_WIDGET (root));
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                  GTK_POLICY_AUTOMATIC);
  gtk_widget_set_vexpand (GTK_WIDGET (scroll), true);
  gtk_box_append (root, GTK_WIDGET (scroll));
  body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 12));
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (body));
  feedback = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_wrap (feedback, true);
  gtk_label_set_wrap_mode (feedback, PANGO_WRAP_WORD_CHAR);
  gtk_label_set_xalign (feedback, 0);
  gtk_widget_add_css_class (GTK_WIDGET (feedback), "error");
  gtk_widget_set_visible (GTK_WIDGET (feedback), false);
  gtk_box_append (root, GTK_WIDGET (feedback));
  buttons = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
  gtk_widget_set_halign (GTK_WIDGET (buttons), GTK_ALIGN_END);
  gtk_box_append (root, GTK_WIDGET (buttons));
  button (buttons, _ ("cancel"), [w = window] { gtk_window_destroy (w); });
  bind_input (GTK_WIDGET (window),
              { .key = [w = window] (guint key, GdkModifierType)
                  {
                    if (key != GDK_KEY_Escape)
                      return false;
                    gtk_window_close (w);
                    return true;
                  } });
}

void
form::accept (const char *label, action submit) const
{
  auto *apply = button (buttons, label,
                        [dialog = *this, submit = std::move (submit)]
                          {
                            try
                              {
                                submit ();
                              }
                            catch (const std::exception &e)
                              {
                                dialog.error (e.what ());
                                return;
                              }
                            gtk_window_destroy (dialog.window);
                          });
  gtk_widget_add_css_class (apply, "suggested-action");
  gtk_window_set_default_widget (window, apply);
  gtk_window_present (window);
}

void
form::error (const char *message) const
{
  gtk_label_set_text (feedback, message);
  gtk_widget_set_visible (GTK_WIDGET (feedback), true);
}

GtkBox *
section (GtkBox *body, const char *label)
{
  auto *group = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  auto *heading = gtk_label_new (label);
  gtk_label_set_xalign (GTK_LABEL (heading), 0);
  gtk_widget_add_css_class (heading, "heading");
  gtk_box_append (group, heading);
  gtk_box_append (body, GTK_WIDGET (group));
  return group;
}

static GtkWidget *
_field (GtkBox *body, const char *title, GtkWidget *control)
{
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8));
  auto *label = GTK_LABEL (gtk_label_new (title));
  gtk_label_set_mnemonic_widget (label, control);
  gtk_label_set_xalign (label, 0);
  gtk_label_set_wrap (label, true);
  gtk_label_set_width_chars (label, 20);
  gtk_label_set_max_width_chars (label, 20);
  gtk_accessible_update_property (GTK_ACCESSIBLE (control),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
  gtk_widget_set_hexpand (control, true);
  gtk_box_append (row, GTK_WIDGET (label));
  gtk_box_append (row, control);
  gtk_box_append (body, GTK_WIDGET (row));
  return control;
}

GtkDropDown *
choice (GtkBox *body, const char *label,
        const std::vector<const char *> &names, unsigned index)
{
  auto *items = gtk_string_list_new (nullptr);
  for (auto *name : names)
    gtk_string_list_append (items, name);
  auto *widget = gtk_drop_down_new (G_LIST_MODEL (items), nullptr);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (widget), index);
  return GTK_DROP_DOWN (_field (body, label, widget));
}

void
changed (GtkDropDown *widget, std::function<void (unsigned)> run)
{
  using callback = std::function<void (unsigned)>;
  g_signal_connect_data (
      widget, "notify::selected",
      G_CALLBACK (+[] (GtkDropDown *source, GParamSpec *, callback *task)
                    { (*task) (read (source)); }),
      new callback (run), [] (gpointer data, GClosure *)
        { delete static_cast<callback *> (data); }, G_CONNECT_DEFAULT);
  run (read (widget));
}

GtkCheckButton *
toggle (GtkBox *body, const char *label, bool active)
{
  auto *widget = GTK_CHECK_BUTTON (gtk_check_button_new_with_label (label));
  gtk_check_button_set_active (widget, active);
  gtk_box_append (body, GTK_WIDGET (widget));
  return widget;
}

GtkSpinButton *
number (GtkBox *body, const char *label, int minimum, int maximum, int initial)
{
  auto *control = gtk_spin_button_new_with_range (minimum, maximum, 1);
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (control), initial);
  return GTK_SPIN_BUTTON (_field (body, label, control));
}

GtkEntry *
text (GtkBox *body, const char *label, const std::string &initial)
{
  auto *entry = gtk_entry_new ();
  gtk_editable_set_text (GTK_EDITABLE (entry), initial.c_str ());
  return GTK_ENTRY (_field (body, label, entry));
}

GtkEntry *
path (GtkBox *body, const char *label, file_choice type,
      const std::filesystem::path &initial)
{
  auto *entry = text (body, label, initial.string ());
  auto *row = GTK_BOX (gtk_widget_get_parent (GTK_WIDGET (entry)));
  button (row, _ ("browse"),
          [=]
            {
              choose_files (
                  GTK_WIDGET (entry), type, label,
                  [=] (file_reply reply)
                    {
                      if (!reply.error.empty ())
                        ask (GTK_WIDGET (entry), reply.error.c_str (), {});
                      if (!reply.paths.empty ())
                        gtk_editable_set_text (GTK_EDITABLE (entry),
                                               reply.paths.front ().c_str ());
                    },
                  read (entry));
            });
  return entry;
}

metadata_inputs::metadata_inputs (GtkBox *body,
                                  const metadata_fields &defaults)
{
  for (auto key :
       { N_ ("artist"), N_ ("copyright"), N_ ("title"), N_ ("description") })
    {
      auto it = defaults.find (key);
      entries.emplace (
          key, text (body, _ (key), it == defaults.end () ? "" : it->second));
    }
}

metadata_fields
metadata_inputs::get () const
{
  metadata_fields result;
  for (auto [name, entry] : entries)
    if (auto value = read (entry); !value.empty ())
      result.emplace (name, std::move (value));
  return result;
}
}
