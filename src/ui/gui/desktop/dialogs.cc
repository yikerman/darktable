/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/dialogs.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"

#include <glib/gi18n.h>
#include <map>
#include <memory>
#include <utility>

namespace dt
{
namespace
{
struct pending
{
  GtkWidget *receiver;
  GtkWidget *popup = nullptr;
  gtk::connections links{};
  gtk::source closing{};
  gtk::owned<GCancellable> stop{ g_cancellable_new () };
  std::vector<menu_action> actions;
  file_choice choice{};
  std::function<void (file_reply)> respond;
};

using owner = std::shared_ptr<pending>;
using ticket = std::weak_ptr<pending>;

static owner
_begin (GtkWidget *receiver)
{
  cancel_dialog (receiver);
  auto p = std::make_shared<pending> ();
  p->receiver = receiver;
  p->links.push_back (gtk::connect (receiver, "unmap",
                                    [receiver] { cancel_dialog (receiver); }));
  gtk::attach<owner> (receiver, p);
  return p;
}

// revoke first. closing or restoring focus may synchronously open another
// prompt.
static bool
_finish (pending &p, bool answered)
{
  auto *receiver = std::exchange (p.receiver, nullptr);
  const auto held = gtk::hold (receiver);
  gtk::detach<owner> (receiver);
  p.links.clear ();
  p.closing = {};
  if (p.popup)
    {
      gtk_widget_insert_action_group (p.popup, "prompt", nullptr);
      if (GTK_IS_POPOVER (p.popup))
        {
          gtk_popover_popdown (GTK_POPOVER (p.popup));
          gtk_widget_unparent (p.popup);
        }
      else
        gtk_window_destroy (GTK_WINDOW (p.popup));
    }
  else if (!answered)
    g_cancellable_cancel (p.stop.get ());
  if (answered && gtk_widget_get_mapped (receiver))
    gtk_widget_grab_focus (receiver);
  return answered && gtk_widget_get_mapped (receiver)
         && !gtk::attached<owner> (receiver);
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

static void
_attach (const owner &p, GVariant *selected = nullptr)
{
  auto *group = g_simple_action_group_new ();
  auto add
      = [&] (GSimpleAction *action, guint index = GTK_INVALID_LIST_POSITION)
    {
      gtk::on (action, "activate",
               [target = ticket (p), index] (GSimpleAction *, GVariant *value)
                 {
                   if (auto state = target.lock ())
                     _answer (*state,
                              value ? g_variant_get_uint32 (value) : index);
                 });
      g_action_map_add_action (G_ACTION_MAP (group), G_ACTION (action));
      g_object_unref (action);
    };
  add (g_simple_action_new ("activate", G_VARIANT_TYPE_UINT32));
  auto *disabled = g_simple_action_new ("disabled", G_VARIANT_TYPE_UINT32);
  g_simple_action_set_enabled (disabled, false);
  add (disabled);
  if (selected)
    add (g_simple_action_new_stateful ("select", G_VARIANT_TYPE_UINT32,
                                       selected));
  for (guint i = 0; i < p->actions.size (); ++i)
    if (const auto checked = p->actions[i].checked)
      {
        auto *toggle = g_simple_action_new_stateful (
            ("toggle" + std::to_string (i)).c_str (), nullptr,
            g_variant_new_boolean (*checked));
        g_simple_action_set_enabled (toggle, bool (p->actions[i].activate));
        add (toggle, i);
      }
  gtk_widget_insert_action_group (p->popup, "prompt", G_ACTION_GROUP (group));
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
_chosen (GtkFileDialog *dialog, GAsyncResult *result, const ticket &reply_to)
{
  const auto p = reply_to.lock ();
  if (!p || !p->receiver)
    return;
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
  const auto *slot = gtk::attached<owner> (receiver);
  if (!slot)
    return;
  const auto p = *slot;
  _finish (*p, false);
}

static void
_populate (const owner &p, std::vector<menu_action> actions)
{
  p->actions = std::move (actions);
  g_autoptr (GMenu) model = g_menu_new ();
  g_autoptr (GMenu) section = nullptr;
  // each section owns its own branches, including identically named ones
  std::map<std::pair<GMenu *, std::string_view>, GMenu *> folders;
  guint selected = GTK_INVALID_LIST_POSITION;
  bool choices = false;
  for (guint i = 0; i < p->actions.size (); ++i)
    {
      auto *item
          = g_menu_item_new (_literal (p->actions[i].label).c_str (), nullptr);
      const auto &action = p->actions[i];
      if (action.section)
        {
          g_clear_object (&section);
          section = g_menu_new ();
          g_menu_append_section (model, nullptr, G_MENU_MODEL (section));
        }
      if (action.selected)
        {
          choices = true;
          if (*action.selected)
            selected = i;
        }
      if (action.checked)
        g_menu_item_set_detailed_action (
            item, ("prompt.toggle" + std::to_string (i)).c_str ());
      else
        g_menu_item_set_action_and_target (item,
                                           !action.activate ? "prompt.disabled"
                                           : action.selected
                                               ? "prompt.select"
                                               : "prompt.activate",
                                           "u", i);
      auto *parent = section ? section : model;
      for (const auto &name : action.path)
        {
          auto &next = folders[{ parent, name }];
          if (!next)
            {
              next = g_menu_new ();
              g_menu_append_submenu (parent, _literal (name).c_str (),
                                     G_MENU_MODEL (next));
              g_object_unref (next);
            }
          parent = next;
        }
      g_menu_append_item (parent, item);
      g_object_unref (item);
    }

  gtk_popover_menu_set_menu_model (GTK_POPOVER_MENU (p->popup),
                                   G_MENU_MODEL (model));
  if (!p->actions.empty ())
    _attach (p, choices ? g_variant_new_uint32 (selected) : nullptr);
}

void
set_menu_actions (GtkPopover *popup, std::vector<menu_action> actions)
{
  auto *menu = GTK_WIDGET (popup);
  auto *receiver = gtk_widget_get_parent (menu);
  if (!receiver)
    return;
  const auto *slot = gtk::attached<owner> (receiver);
  if (!slot || (*slot)->popup != menu || (*slot)->closing)
    return;
  const auto p = *slot;
  _populate (p, std::move (actions));
  gtk_widget_child_focus (menu, GTK_DIR_TAB_FORWARD);
}

GtkPopover *
popup_menu (GtkWidget *receiver, std::vector<menu_action> actions,
            const GdkRectangle *point)
{
  const auto p = _begin (receiver);
  auto *menu = gtk_popover_menu_new_from_model_full (nullptr,
                                                     GTK_POPOVER_MENU_NESTED);
  p->popup = menu;
  _populate (p, std::move (actions));
  p->links.push_back (gtk::connect (
      menu, "closed",
      [state = p.get ()]
        {
          // GTK closes the menu before dispatching the selected action
          state->closing = gtk::idle (
              [target = ticket (*gtk::attached<owner> (state->receiver))]
                {
                  if (const auto open = target.lock ())
                    {
                      // a newer popover may already own keyboard focus
                      auto *focus = gtk_root_get_focus (
                          gtk_widget_get_root (open->receiver));
                      auto *menu = focus ? gtk_widget_get_ancestor (
                                               focus, GTK_TYPE_POPOVER)
                                         : nullptr;
                      _finish (*open, !menu || menu == open->popup);
                    }
                });
        }));
  gtk_widget_set_parent (menu, receiver);
  if (point)
    gtk_popover_set_pointing_to (GTK_POPOVER (menu), point);
  gtk_popover_popup (GTK_POPOVER (menu));
  return GTK_POPOVER (menu);
}

static void
_ask (GtkWidget *receiver, const char *title, const char *message,
      std::vector<menu_action> answers, guint cancel,
      GtkWidget *option = nullptr)
{
  const auto p = _begin (receiver);
  p->actions = std::move (answers);
  p->popup = GTK_WIDGET (g_object_new (
      GTK_TYPE_WINDOW, "accessible-role", GTK_ACCESSIBLE_ROLE_ALERT_DIALOG,
      "transient-for", gtk_widget_get_root (receiver), "modal", true,
      "resizable", false, "title", title, nullptr));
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
  if (option)
    gtk_box_append (GTK_BOX (body), option);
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
      if (i == cancel)
        {
          gtk_window_set_default_widget (dialog, button);
          gtk_window_set_focus (dialog, button);
        }
    }
  gtk::on (dialog, "close-request",
           [cancel] (GtkWidget *window)
             {
               return bool (gtk_widget_activate_action (
                   window, "prompt.activate", "u", cancel));
             });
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
ask (GtkWidget *receiver, const char *message,
     std::vector<menu_action> answers, std::function<void ()> dismissed)
{
  answers.insert (answers.begin (), { _ ("cancel"), std::move (dismissed) });
  _ask (receiver, "darktable", message, std::move (answers), 0);
}

void
ask_batch (GtkWidget *receiver, const char *title, const char *message,
           std::vector<std::string> labels,
           std::function<void (std::size_t, bool)> reply)
{
  pre (!labels.empty ());
  auto *check = gtk_check_button_new_with_label (_ ("apply to all"));
  auto apply = std::make_shared<bool> (false);
  gtk::on (check, "toggled", [apply] (GtkCheckButton *button)
             { *apply = gtk_check_button_get_active (button); });
  std::vector<menu_action> answers;
  for (std::size_t i = 0; i < labels.size (); ++i)
    answers.push_back (
        { std::move (labels[i]), [i, apply, reply] { reply (i, *apply); } });
  _ask (receiver, title, message, std::move (answers), labels.size () - 1,
        check);
}

void
confirm (GtkWidget *receiver, const char *title, const char *message,
         std::function<void ()> yes)
{
  _ask (receiver, title, message,
        { { _ ("yes"), std::move (yes) }, { _ ("no"), {} } }, 1);
}

void
choose_files (GtkWidget *receiver, file_choice choice, const char *title,
              std::function<void (file_reply)> respond,
              const std::filesystem::path &initial, const file_filter &filter)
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
  else if (!filter.folder.empty ())
    {
      gtk::owned<GFile> folder (g_file_new_for_path (filter.folder.c_str ()));
      gtk_file_dialog_set_initial_folder (dialog, folder.get ());
    }
  if (filter.name)
    {
      gtk::owned<GListStore> filters (g_list_store_new (GTK_TYPE_FILE_FILTER));
      const auto add = [&] (const char *name)
        {
          auto *entry = gtk_file_filter_new ();
          gtk_file_filter_set_name (entry, name);
          g_list_store_append (filters.get (), entry);
          g_object_unref (entry);
          return entry;
        };
      auto *selected = add (filter.name);
      for (const auto *suffix : filter.suffixes)
        gtk_file_filter_add_suffix (selected, suffix);
      gtk_file_filter_add_pattern (add (_ ("all files")), "*");
      gtk_file_dialog_set_filters (dialog, G_LIST_MODEL (filters.get ()));
      gtk_file_dialog_set_default_filter (dialog, selected);
    }
  const auto show
      = choice == file_choice::open        ? gtk_file_dialog_open
        : choice == file_choice::open_many ? gtk_file_dialog_open_multiple
        : choice == file_choice::folder    ? gtk_file_dialog_select_folder
                                           : gtk_file_dialog_save;
  gtk::async ([target = ticket (p)] (GtkFileDialog *from, GAsyncResult *result)
                { _chosen (from, result, target); }, show, dialog,
              GTK_WINDOW (gtk_widget_get_root (receiver)), p->stop.get ());
  g_object_unref (dialog);
}
}
