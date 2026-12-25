/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/desktop/input.h"

#include <glib/gi18n.h>
#include <memory>
#include <utility>

namespace dt
{
namespace
{
constexpr char key[] = "dt-pending-dialog";

struct pending
{
  GtkWidget *receiver;
  gulong unmap;
  GtkWidget *popup = nullptr;
  GCancellable *stop = g_cancellable_new ();
  std::vector<menu_action> actions;
  file_choice choice{};
  std::function<void (file_reply)> respond;

  ~pending () { g_object_unref (stop); }
};

using owner = std::shared_ptr<pending>;
using ticket = std::weak_ptr<pending>;

static owner
_begin (GtkWidget *receiver)
{
  cancel_dialog (receiver);
  auto p = std::make_shared<pending> ();
  p->receiver = receiver;
  p->unmap = g_signal_connect (receiver, "unmap",
                               G_CALLBACK (+[] (GtkWidget *widget, gpointer)
                                             { cancel_dialog (widget); }),
                               nullptr);
  g_object_set_data_full (G_OBJECT (receiver), key, new owner (p),
                          [] (gpointer data)
                            { delete static_cast<owner *> (data); });
  return p;
}

// revoke first. closing or restoring focus may synchronously open another
// prompt.
static bool
_finish (pending &p, bool answered)
{
  auto *receiver = std::exchange (p.receiver, nullptr);
  g_object_ref (receiver);
  g_object_set_data (G_OBJECT (receiver), key, nullptr);
  g_signal_handler_disconnect (receiver, p.unmap);
  if (p.popup)
    {
      gtk_widget_insert_action_group (p.popup, "prompt", nullptr);
      if (GTK_IS_POPOVER (p.popup))
        {
          g_signal_handlers_disconnect_by_data (p.popup, &p);
          gtk_popover_popdown (GTK_POPOVER (p.popup));
          gtk_widget_unparent (p.popup);
        }
      else
        gtk_window_destroy (GTK_WINDOW (p.popup));
    }
  else if (!answered)
    g_cancellable_cancel (p.stop);
  if (answered && gtk_widget_get_mapped (receiver))
    gtk_widget_grab_focus (receiver);
  const bool current = answered && gtk_widget_get_mapped (receiver)
                       && !g_object_get_data (G_OBJECT (receiver), key);
  g_object_unref (receiver);
  return current;
}

static void
_answer (pending &p, unsigned int index)
{
  if (!p.receiver || index >= p.actions.size ())
    return;
  auto run = std::move (p.actions[index].activate);
  if (_finish (p, true) && run)
    run ();
}

static std::string
_literal (const std::string &label)
{
  std::string result;
  for (char ch : label)
    {
      if (ch == '_')
        result += '_';
      result += ch;
    }
  return result;
}

static owner
_receive (gpointer data)
{
  std::unique_ptr<ticket> reply (static_cast<ticket *> (data));
  auto p = reply->lock ();
  return p && p->receiver ? p : nullptr;
}

static void
_attach (const owner &p)
{
  auto *group = g_simple_action_group_new ();
  auto *action = g_simple_action_new ("activate", G_VARIANT_TYPE_UINT32);
  g_signal_connect_data (
      action, "activate",
      G_CALLBACK (+[] (GSimpleAction *, GVariant *value, ticket *target)
                    {
                      if (auto state = target->lock ())
                        _answer (*state, g_variant_get_uint32 (value));
                    }),
      new ticket (p), [] (gpointer t, GClosure *)
        { delete static_cast<ticket *> (t); }, G_CONNECT_DEFAULT);
  g_action_map_add_action (G_ACTION_MAP (group), G_ACTION (action));
  gtk_widget_insert_action_group (p->popup, "prompt", G_ACTION_GROUP (group));
  g_object_unref (action);
  g_object_unref (group);
}

static void
_append (file_reply &reply, GFile *file)
{
  if (!file)
    return;
  auto *path = g_file_get_path (file);
  if (path)
    reply.paths.emplace_back (path);
  else
    reply.error = _ ("a local file is required");
  g_free (path);
  g_object_unref (file);
}

static void
_chosen (GObject *source, GAsyncResult *result, gpointer data)
{
  auto p = _receive (data);
  if (!p)
    return;
  auto *dialog = GTK_FILE_DIALOG (source);
  GError *error = nullptr;
  file_reply reply;
  switch (p->choice)
    {
    case file_choice::open:
      _append (reply, gtk_file_dialog_open_finish (dialog, result, &error));
      break;
    case file_choice::save:
      _append (reply, gtk_file_dialog_save_finish (dialog, result, &error));
      break;
    case file_choice::folder:
      _append (reply,
               gtk_file_dialog_select_folder_finish (dialog, result, &error));
      break;
    case file_choice::open_many:
      if (auto *files
          = gtk_file_dialog_open_multiple_finish (dialog, result, &error))
        {
          for (guint i = 0; i < g_list_model_get_n_items (files); ++i)
            _append (reply, G_FILE (g_list_model_get_item (files, i)));
          g_object_unref (files);
        }
      break;
    }
  if (error
      && !g_error_matches (error, GTK_DIALOG_ERROR,
                           GTK_DIALOG_ERROR_DISMISSED))
    reply.error = error->message;
  g_clear_error (&error);
  if (!reply.error.empty ())
    reply.paths.clear ();
  if (_finish (*p, true))
    p->respond (std::move (reply));
}
}

void
cancel_dialog (GtkWidget *receiver)
{
  const auto *slot
      = static_cast<owner *> (g_object_get_data (G_OBJECT (receiver), key));
  if (!slot)
    return;
  const auto p = *slot;
  _finish (*p, false);
}

GtkPopover *
popup_menu (GtkWidget *receiver, std::vector<menu_action> actions,
            const GdkRectangle *point)
{
  const auto p = _begin (receiver);
  p->actions = std::move (actions);
  auto *model = g_menu_new ();
  for (guint i = 0; i < p->actions.size (); ++i)
    {
      auto *item
          = g_menu_item_new (_literal (p->actions[i].label).c_str (), nullptr);
      g_menu_item_set_action_and_target (item, "prompt.activate", "u", i);
      g_menu_append_item (model, item);
      g_object_unref (item);
    }

  auto *menu = gtk_popover_menu_new_from_model (G_MENU_MODEL (model));
  g_object_unref (model);
  p->popup = menu;
  _attach (p);
  g_signal_connect (
      menu, "closed",
      G_CALLBACK (+[] (GtkPopover *, pending *state)
                    {
                      // GTK closes the menu before dispatching the selected
                      // action
                      auto *active = static_cast<owner *> (
                          g_object_get_data (G_OBJECT (state->receiver), key));
                      g_idle_add_once (
                          [] (gpointer data)
                            {
                              if (auto open = _receive (data))
                                _finish (*open, true);
                            },
                          new ticket (*active));
                    }),
      p.get ());
  gtk_widget_set_parent (menu, receiver);
  if (point)
    gtk_popover_set_pointing_to (GTK_POPOVER (menu), point);
  gtk_popover_popup (GTK_POPOVER (menu));
  return GTK_POPOVER (menu);
}

void
ask (GtkWidget *receiver, const char *message,
     std::vector<menu_action> answers, std::function<void ()> dismissed)
{
  const auto p = _begin (receiver);
  p->actions = std::move (answers);
  p->actions.insert (p->actions.begin (),
                     { _ ("cancel"), std::move (dismissed) });
  p->popup = GTK_WIDGET (g_object_new (
      GTK_TYPE_WINDOW, "accessible-role", GTK_ACCESSIBLE_ROLE_ALERT_DIALOG,
      "transient-for", gtk_widget_get_root (receiver), "modal", true,
      "resizable", false, "title", "darktable", nullptr));
  auto *dialog = GTK_WINDOW (p->popup);
  _attach (p);
  auto *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 18);
  gtk_widget_set_margin_start (body, 18);
  gtk_widget_set_margin_end (body, 18);
  gtk_widget_set_margin_top (body, 18);
  gtk_widget_set_margin_bottom (body, 18);
  auto *label = gtk_label_new (message);
  gtk_label_set_wrap (GTK_LABEL (label), true);
  gtk_label_set_max_width_chars (GTK_LABEL (label), 60);
  gtk_box_append (GTK_BOX (body), label);
  auto *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_halign (buttons, GTK_ALIGN_END);
  gtk_box_append (GTK_BOX (body), buttons);
  gtk_window_set_child (dialog, body);
  gtk_accessible_update_relation (GTK_ACCESSIBLE (dialog),
                                  GTK_ACCESSIBLE_RELATION_LABELLED_BY, label,
                                  nullptr, -1);
  for (guint i = 0; i < p->actions.size (); ++i)
    {
      auto *button = gtk_button_new_with_label (p->actions[i].label.c_str ());
      gtk_actionable_set_action_target (GTK_ACTIONABLE (button), "u", i);
      gtk_actionable_set_action_name (GTK_ACTIONABLE (button),
                                      "prompt.activate");
      gtk_box_append (GTK_BOX (buttons), button);
      if (!i)
        gtk_window_set_default_widget (dialog, button);
    }
  g_signal_connect (dialog, "close-request",
                    G_CALLBACK (+[] (GtkWindow *window, gpointer) -> gboolean
                                  {
                                    return gtk_widget_activate_action (
                                        GTK_WIDGET (window), "prompt.activate",
                                        "u", 0);
                                  }),
                    nullptr);
  bind_input (p->popup, { .key = [dialog] (guint k, GdkModifierType)
                            {
                              if (k != GDK_KEY_Escape)
                                return false;
                              gtk_window_close (dialog);
                              return true;
                            } });
  gtk_window_present (dialog);
}

void
choose_files (GtkWidget *receiver, file_choice choice, const char *title,
              std::function<void (file_reply)> respond,
              const std::filesystem::path &initial)
{
  auto p = _begin (receiver);
  p->choice = choice;
  p->respond = std::move (respond);
  auto *dialog = gtk_file_dialog_new ();
  gtk_file_dialog_set_title (dialog, title);
  if (!initial.empty ())
    {
      auto *file = g_file_new_for_path (initial.c_str ());
      if (choice == file_choice::folder)
        gtk_file_dialog_set_initial_folder (dialog, file);
      else
        gtk_file_dialog_set_initial_file (dialog, file);
      g_object_unref (file);
    }
  const auto show
      = choice == file_choice::open        ? gtk_file_dialog_open
        : choice == file_choice::open_many ? gtk_file_dialog_open_multiple
        : choice == file_choice::folder    ? gtk_file_dialog_select_folder
                                           : gtk_file_dialog_save;
  show (dialog, GTK_WINDOW (gtk_widget_get_root (receiver)), p->stop, _chosen,
        new ticket (p));
  g_object_unref (dialog);
}
}
