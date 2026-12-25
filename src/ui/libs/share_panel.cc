/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/share_panel.hpp"
#include "catalog/catalog_facts.h"
#include "ui/gui/preferences_dialogs.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <set>
#include <utility>

namespace dt::share
{
namespace
{
using namespace dt::files;
using account_reply = std::pair<account_action, std::vector<account>>;
using response = std::variant<report, std::vector<album>, account_reply>;

GtkLabel *
_label (GtkBox *parent, const std::string &message)
{
  auto *widget = gtk_label_new (message.c_str ());
  gtk_label_set_wrap (GTK_LABEL (widget), true);
  gtk_label_set_wrap_mode (GTK_LABEL (widget), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_xalign (GTK_LABEL (widget), 0);
  gtk_widget_set_halign (widget, GTK_ALIGN_FILL);
  gtk_box_append (parent, widget);
  return GTK_LABEL (widget);
}

std::string
_line (file_status status, const std::filesystem::path &path)
{
  const char *name = status == file_status::delivered ? _ ("exported")
                     : status == file_status::skipped ? _ ("skipped")
                     : status == file_status::failed
                         ? _ ("failed")
                         : _ ("file delivery unknown");
  return name + std::string (" - ") + path.filename ().string () + "\n";
}

const char *
_action (const std::string &action)
{
  return action == "email"                        ? _ ("mail draft")
         : action == "pwg.categories.add"         ? _ ("create album")
         : action == "pwg.images.setInfo"         ? _ ("update metadata")
         : action == "pwg.images.uploadCompleted" ? _ ("finish album")
                                                  : _ ("upload photo");
}

std::string
_receipt (const std::string &key, const std::string &action,
          handoff_status status)
{
  const auto *outcome = status == handoff_status::delivered ? _ ("accepted")
                        : status == handoff_status::undelivered
                            ? _ ("refused")
                            : _ ("outcome unknown - check the destination "
                                 "before trying again");
  return _action (action) + std::string (" - ") + outcome + " (" + key + ")\n";
}

std::string
_summary (const report &result)
{
  std::string lines;
  for (const auto &photo : result.photos)
    {
      if (!photo.file)
        {
          lines += std::string (_ ("canceled")) + " - "
                   + photo.path.filename ().string () + "\n";
          continue;
        }
      lines += _line (photo.file->status, photo.path);
      if (!photo.file->message.empty ())
        lines += photo.file->message + "\n";
    }
  for (const auto &item : result.companions)
    lines += _line (item.file.status, item.path);
  for (const auto &r : result.receipts)
    lines += _receipt (r.key, r.action, r.status);
  for (const auto &message : result.messages)
    lines += message + "\n";
  if (result.canceled)
    lines += _ ("canceled - completed exports are kept");
  return lines;
}

struct sheet : std::enable_shared_from_this<sheet>
{
  work_queue &workers;
  std::filesystem::path database;
  photo_batch batch;
  services external;
  keyring vault;
  form dialog;
  GtkBox *controls, *local, *mail, *remote, *create;
  GtkDropDown *kind, *saved, *selected, *parent, *level, *on_conflict;
  GtkEntry *title, *author, *subject, *body, *server, *user, *password,
      *new_name;
  GtkCheckButton *tags, *limit;
  GtkWidget *submit, *stop;
  GtkLabel *message;
  std::vector<album> choices;
  std::vector<account> accounts;
  std::optional<job<response>> pending;
  guint timer = 0;
  std::uint64_t generation = 0, submitted = 0;
  bool closed = false, complete = false;

  sheet (GtkWindow *host, work_queue &workers, std::filesystem::path database,
         photo_batch batch, services external, keyring vault)
      : workers (workers), database (std::move (database)),
        batch (std::move (batch)), external (std::move (external)),
        vault (std::move (vault)), dialog (host, _ ("share photographs"))
  {
  }

  ~sheet () { close (); }

  void
  close ()
  {
    closed = true;
    if (timer)
      g_source_remove (std::exchange (timer, 0));
    if (pending)
      pending->cancel ();
  }

  template <typename F>
  auto
  bind (F callback)
  {
    return [weak = weak_from_this (), callback] (auto... values)
      {
        if (auto s = weak.lock (); s && !s->closed)
          {
            try
              {
                callback (*s, values...);
              }
            catch (const std::exception &e)
              {
                s->dialog.error (e.what ());
              }
          }
      };
  }

  void
  reset_albums (std::vector<album> list = {})
  {
    choices = std::move (list);
    auto set = [&] (GtkDropDown *widget, const char *first)
      {
        auto *entries = gtk_string_list_new (nullptr);
        gtk_string_list_append (entries, first);
        for (const auto &a : choices)
          {
            const auto label = std::string (a.depth * 3, ' ') + a.name + " ("
                               + std::to_string (a.photos) + ")";
            gtk_string_list_append (entries, label.c_str ());
          }
        gtk_drop_down_set_model (widget, G_LIST_MODEL (entries));
        g_object_unref (entries);
        gtk_drop_down_set_selected (widget, 0);
      };
    set (selected, _ ("create a new album"));
    set (parent, _ ("no parent"));
    if (!choices.empty ())
      gtk_drop_down_set_selected (selected, 1);
  }

  account
  login () const
  {
    return { read (server), read (user), read (password) };
  }

  destination
  settings () const
  {
    switch (read (kind))
      {
      case 0:
        return { gallery{ read (title) } };
      case 1:
        return { book{ read (title), read (author) } };
      case 2:
        return { email{ read (subject), read (body) } };
      }
    const auto name = read (selected) == 0 ? read (new_name) : std::string{};
    if (read (selected) == 0 && name.empty ())
      throw std::invalid_argument (_ ("enter an album name"));
    const auto n = read (selected) == 0 ? read (parent) : read (selected);
    const auto id = n ? choices.at (n - 1).id : 0;
    constexpr visibility levels[]{ visibility::owner, visibility::family,
                                   visibility::friends, visibility::contacts,
                                   visibility::everyone };
    piwigo options{ login (), id, name, levels[read (level)],
                    conflict (read (on_conflict)) };
    if (options.login.server.empty () || options.login.user.empty ()
        || options.login.password.empty ())
      throw std::invalid_argument (
          _ ("enter the Piwigo server, user and password"));
    if (read (tags))
      {
        auto store = catalog_store::read_only (database);
        for (const auto &photo : batch.items)
          {
            // Piwigo tags are flat, each level of a hierarchy becomes one
            std::set<std::string> levels;
            for (const auto &name : read_facts (store, photo.version).tags)
              {
                if (name.starts_with ("darktable|"))
                  continue;
                if (name.find (',') != name.npos)
                  throw std::invalid_argument (
                      _ ("Piwigo tags cannot contain a comma"));
                for (std::size_t begin = 0, end; begin <= name.size ();
                     begin = end + 1)
                  {
                    end = std::min (name.find ('|', begin), name.size ());
                    if (end > begin)
                      levels.insert (name.substr (begin, end - begin));
                  }
              }
            std::string names;
            for (const auto &level : levels)
              names += (names.empty () ? "" : ",") + level;
            if (!names.empty ())
              options.tags.emplace (photo.version, std::move (names));
          }
      }
    return { std::move (options) };
  }

  void
  fill (unsigned index)
  {
    if (index >= accounts.size ())
      return;
    const auto login = accounts[index]; // the password goes last, editing the
                                        // others clears it
    gtk_editable_set_text (GTK_EDITABLE (server), login.server.c_str ());
    gtk_editable_set_text (GTK_EDITABLE (user), login.user.c_str ());
    gtk_editable_set_text (GTK_EDITABLE (password), login.password.c_str ());
  }

  void
  reset_accounts (std::vector<account> list)
  {
    accounts = std::move (list);
    auto *entries = gtk_string_list_new (nullptr);
    for (const auto &a : accounts)
      gtk_string_list_append (entries, (a.user + " - " + a.server).c_str ());
    gtk_drop_down_set_model (saved, G_LIST_MODEL (entries));
    g_object_unref (entries);
    gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (saved)),
                            !accounts.empty ());
    fill (0);
  }

  // the receiver keeps no key to reconcile against, only the user can look
  // there
  void
  unresolved ()
  {
    auto store = catalog_store::read_only (database);
    for (const auto &entry : unresolved_handoffs (store))
      {
        if (entry.status != handoff_status::unknown
            || !entry.request.key.starts_with ("share/"))
          continue;
        auto *group = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
        gtk_box_append (dialog.body, GTK_WIDGET (group));
        _label (group, _receipt (entry.request.key, entry.request.destination,
                                 entry.status));
        auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
        gtk_box_append (group, GTK_WIDGET (row));
        for (const auto status :
             { handoff_status::delivered, handoff_status::undelivered })
          button (row,
                  status == handoff_status::delivered
                      ? _ ("it completed")
                      : _ ("it did not complete"),
                  bind (
                      [entry, status, group] (sheet &s)
                        {
                          auto writer = catalog_store::existing (s.database);
                          confirm_handoff (writer, entry, status);
                          gtk_widget_set_visible (GTK_WIDGET (group), false);
                        }));
      }
  }

  void
  busy (bool running)
  {
    gtk_widget_set_sensitive (GTK_WIDGET (controls), !running);
    gtk_widget_set_sensitive (submit, !running);
    gtk_widget_set_visible (stop, running);
  }

  void
  finish ()
  {
    auto work = std::move (*pending);
    pending.reset ();
    busy (false);
    gtk_label_set_text (message, "");
    try
      {
        auto value = work.get ();
        if (submitted != generation && !std::holds_alternative<report> (value))
          return;
        if (auto *list = std::get_if<std::vector<album>> (&value))
          {
            reset_albums (std::move (*list));
            gtk_label_set_text (message, _ ("album list refreshed"));
          }
        else if (auto *answer = std::get_if<account_reply> (&value))
          {
            auto &[action, list] = *answer;
            const bool found = !list.empty ();
            if (action == account_action::load)
              reset_accounts (std::move (list));
            gtk_label_set_text (message,
                                action == account_action::save
                                    ? _ ("account saved in the keyring")
                                : action == account_action::forget
                                    ? _ ("account removed from the keyring")
                                : found ? _ ("saved accounts loaded")
                                        : _ ("no saved accounts"));
          }
        else
          {
            complete = true;
            gtk_editable_set_text (GTK_EDITABLE (password), "");
            accounts.clear ();
            gtk_widget_set_visible (GTK_WIDGET (controls), false);
            gtk_widget_set_visible (submit, false);
            auto *close
                = gtk_widget_get_first_child (GTK_WIDGET (dialog.buttons));
            gtk_button_set_label (GTK_BUTTON (close), _ ("close"));
            const auto lines = _summary (std::get<report> (value));
            g_autofree auto *safe
                = g_utf8_make_valid (lines.c_str (), lines.size ());
            gtk_label_set_text (message, safe);
          }
      }
    catch (const job_canceled &)
      {
        gtk_label_set_text (message, _ ("canceled"));
      }
    catch (const std::exception &e)
      {
        dialog.error (e.what ());
      }
  }

  void
  run (const char *progress, std::function<response (std::stop_token)> task)
  {
    if (pending || complete)
      return;
    submitted = generation;
    pending = workers.submit (std::move (task));
    if (!pending)
      throw std::runtime_error (_ ("sharing queue is closed"));
    gtk_widget_set_visible (GTK_WIDGET (dialog.feedback), false);
    gtk_label_set_text (message, progress);
    busy (true);
    using ticket = std::weak_ptr<sheet>;
    timer = g_timeout_add_full (
        G_PRIORITY_DEFAULT, 30,
        [] (gpointer data) -> gboolean
          {
            auto owner = static_cast<ticket *> (data)->lock ();
            if (!owner || owner->closed)
              return G_SOURCE_REMOVE;
            const auto state = owner->pending->status ();
            if (state == job_status::accepted || state == job_status::running)
              return G_SOURCE_CONTINUE;
            owner->timer = 0;
            owner->finish ();
            return G_SOURCE_REMOVE;
          },
        new ticket (weak_from_this ()),
        [] (gpointer data) { delete static_cast<ticket *> (data); });
  }

  void
  select (unsigned index)
  {
    gtk_widget_set_visible (GTK_WIDGET (local), index < 2);
    gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (author)),
                            index == 1);
    gtk_widget_set_visible (GTK_WIDGET (mail), index == 2);
    gtk_widget_set_visible (GTK_WIDGET (remote), index == 3);
    gtk_button_set_label (GTK_BUTTON (submit),
                          index == 0   ? _ ("create gallery")
                          : index == 1 ? _ ("create book")
                          : index == 2 ? _ ("open mail draft")
                                       : _ ("upload to Piwigo"));
    const auto *info
        = index == 0
              ? _ ("creates local PNG previews and index.html in a new folder")
          : index == 1 ? _ ("creates main.tex and photobook.cls - choose "
                            "JPEG, PNG or PDF")
          : index == 2
              ? _ ("opens the mail composer with these attachments - review "
                   "and send there")
              : _ ("uploads JPEG or PNG - the local exports are also kept");
    gtk_label_set_text (message, info);
  }

  void
  build ()
  {
    _label (dialog.body,
            std::to_string (batch.items.size ()) + " " + _ ("photographs")
                + " - "
                + batch.items.front ().output.path.parent_path ().string ());
    controls = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 8));
    gtk_box_append (dialog.body, GTK_WIDGET (controls));
    kind = choice (
        controls, _ ("destination"),
        { _ ("website gallery"), _ ("LaTeX book"), _ ("email"), "Piwigo" }, 0);
    local = section (controls, _ ("publication"));
    title = text (local, _ ("title"), "");
    author = text (local, _ ("author"), "");
    mail = section (controls, _ ("email draft"));
    subject = text (mail, _ ("subject"), _ ("images exported from darktable"));
    body = text (mail, _ ("message"), "");
    limit = toggle (mail, _ ("fit attachments within 1536 pixels"), false);
    remote = section (controls, _ ("Piwigo account"));
    saved = choice (remote, _ ("saved account"), {}, 0);
    gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (saved)), false);
    server = text (remote, _ ("server"), "piwigo.com");
    gtk_widget_set_tooltip_text (
        GTK_WIDGET (server),
        _ ("the server name\ndefault protocol is https\nspecify insecure "
           "protocol http:// explicitly if that protocol is required"));
    user = text (remote, _ ("user"), "");
    password = text (remote, _ ("password"), "");
    gtk_entry_set_visibility (password, false);
    gtk_entry_set_input_purpose (password, GTK_INPUT_PURPOSE_PASSWORD);
    if (vault)
      {
        auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
        gtk_box_append (remote, GTK_WIDGET (row));
        for (auto action : { account_action::load, account_action::save,
                             account_action::forget })
          {
            const auto *label
                = action == account_action::load   ? _ ("load accounts")
                  : action == account_action::save ? _ ("save account")
                                                   : _ ("forget account");
            button (row, label,
                    bind (
                        [action] (sheet &s)
                          {
                            s.run (_ ("accessing the desktop keyring"),
                                   [action, vault = s.vault,
                                    login = s.login ()] (std::stop_token stop)
                                     {
                                       return account_reply{
                                         action, vault (action, login, stop)
                                       };
                                     });
                          }));
          }
      }
    else
      _label (remote,
              _ ("desktop keyring unavailable - passwords will not be saved"));
    changed (saved, bind ([] (sheet &s, unsigned n) { s.fill (n); }));

    button (remote, _ ("sign in and list albums"),
            bind (
                [] (sheet &s)
                  {
                    s.run (_ ("loading albums"),
                           [login = s.login (),
                            post = s.external.post] (std::stop_token stop)
                             { return albums (login, stop, post); });
                  }));
    selected = choice (remote, _ ("album"), { _ ("create a new album") }, 0);
    create = section (remote, _ ("new album"));
    new_name = text (create, _ ("album name"), "");
    parent = choice (create, _ ("parent album"), { _ ("no parent") }, 0);
    changed (
        selected,
        bind ([] (sheet &s, unsigned n)
                { gtk_widget_set_visible (GTK_WIDGET (s.create), n == 0); }));
    for (auto *entry : { server, user, password })
      g_signal_connect_object (
          entry, "changed",
          G_CALLBACK (+[] (GtkEditable *field, GtkWindow *w)
                        {
                          auto owner = static_cast<std::shared_ptr<sheet> *> (
                              g_object_get_data (G_OBJECT (w), "dt-share"));
                          if (!owner || (*owner)->closed)
                            return;
                          auto &s = **owner;
                          ++s.generation;
                          if (field != GTK_EDITABLE (s.password))
                            gtk_editable_set_text (GTK_EDITABLE (s.password),
                                                   "");
                          if (!s.choices.empty ())
                            s.reset_albums ();
                        }),
          dialog.window, G_CONNECT_DEFAULT);
    level = choice (remote, _ ("visible to"),
                    { _ ("only me"), _ ("family"), _ ("friends"),
                      _ ("contacts"), _ ("everyone") },
                    0);
    on_conflict = choice (remote, _ ("matching filename"),
                          { _ ("skip"), _ ("upload another copy"),
                            _ ("update metadata"), _ ("overwrite") },
                          0);
    tags = toggle (remote, _ ("include non-internal tags"), false);
    message = _label (dialog.body, "");
    gtk_label_set_selectable (message, true);
    stop = button (dialog.buttons, _ ("stop"),
                   bind (
                       [] (sheet &s)
                         {
                           if (s.pending)
                             s.pending->cancel ();
                         }));
    gtk_widget_set_visible (stop, false);
    submit = button (
        dialog.buttons, _ ("create gallery"),
        bind (
            [] (sheet &s)
              {
                auto batch = s.batch;
                auto request = s.settings ();
                if (std::holds_alternative<email> (request.settings)
                    && read (s.limit))
                  {
                    if (!batch.delivery.max_width
                        && !batch.delivery.max_height)
                      batch.delivery.upscale = false;
                    for (auto *size : { &batch.delivery.max_width,
                                        &batch.delivery.max_height })
                      *size = *size ? std::min (*size, 1536) : 1536;
                  }
                s.run (_ ("exporting photographs"),
                       [database = s.database, batch = std::move (batch),
                        request = std::move (request),
                        external = s.external] (std::stop_token stop) mutable
                         {
                           auto store = catalog_store::existing (database);
                           return publish (store, std::move (batch), request,
                                           stop, external);
                         });
              }));
    gtk_widget_add_css_class (submit, "suggested-action");
    changed (kind, bind ([] (sheet &s, unsigned n) { s.select (n); }));
    unresolved ();

    g_signal_connect (
        dialog.window, "unmap",
        G_CALLBACK (+[] (GtkWidget *, sheet *s) { s->close (); }), this);
    gtk_window_present (dialog.window);
  }
};
}

void
show (GtkWindow *parent, work_queue &workers, std::filesystem::path database,
      photo_batch batch, services external, keyring vault)
{
  if (batch.items.empty ())
    throw std::invalid_argument (_ ("select a photograph"));
  auto panel = std::make_shared<sheet> (
      parent, workers, std::move (database), std::move (batch),
      std::move (external), std::move (vault));
  using owner = std::shared_ptr<sheet>;
  g_object_set_data_full (G_OBJECT (panel->dialog.window), "dt-share",
                          new owner (panel), [] (gpointer value)
                            { delete static_cast<owner *> (value); });
  try
    {
      panel->build ();
    }
  catch (...)
    {
      gtk_window_destroy (panel->dialog.window);
      throw;
    }
}
}
