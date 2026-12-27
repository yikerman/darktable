/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "fixtures.h"
#include "session/prepare_import.h"
#include "ui/libs/share_panel.hpp"

#include <atomic>
#include <condition_variable>

using namespace dt;
using namespace dt::share;
using cases::check;

static void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  check (bool (ready ()), at);
}

static GtkWidget *
_window ()
{
  auto *windows = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      auto *window = GTK_WINDOW (g_list_model_get_item (windows, i));
      const bool match
          = !g_strcmp0 (gtk_window_get_title (window), "share photographs");
      g_object_unref (window);
      if (match)
        return GTK_WIDGET (window);
    }
  return nullptr;
}

static GtkWidget *
_find (GtkWidget *root, const auto &condition)
{
  if (condition (root))
    return root;
  for (auto *child = gtk_widget_get_first_child (root); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *widget = _find (child, condition))
      return widget;
  return nullptr;
}

static GtkWidget *
_field (GtkWidget *root, const char *label)
{
  auto *title = _find (
      root,
      [&] (auto *widget)
        {
          return GTK_IS_LABEL (widget)
                 && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (widget)), label)
                 && gtk_label_get_mnemonic_widget (GTK_LABEL (widget));
        });
  check (title);
  return gtk_label_get_mnemonic_widget (GTK_LABEL (title));
}

static GtkCheckButton *
_toggle (GtkWidget *root, const char *label)
{
  auto *widget = _find (
      root,
      [&] (auto *w)
        {
          return GTK_IS_CHECK_BUTTON (w)
                 && !g_strcmp0 (
                     gtk_check_button_get_label (GTK_CHECK_BUTTON (w)), label);
        });
  check (widget);
  return GTK_CHECK_BUTTON (widget);
}

static bool
_has (GtkWidget *root, const char *text)
{
  return _find (root,
                [&] (auto *widget)
                  {
                    return GTK_IS_LABEL (widget)
                           && g_strstr_len (
                               gtk_label_get_text (GTK_LABEL (widget)), -1,
                               text);
                  });
}

static void
_click (GtkWidget *root, const char *name)
{
  auto *button = _find (
      root,
      [&] (auto *widget)
        {
          return GTK_IS_BUTTON (widget)
                 && !g_strcmp0 (gtk_button_get_label (GTK_BUTTON (widget)),
                                name);
        });
  check (button && gtk_widget_is_sensitive (button));
  g_signal_emit_by_name (button, "clicked");
}

static void
_choose (GtkWidget *root, const char *label, unsigned index)
{
  gtk_drop_down_set_selected (GTK_DROP_DOWN (_field (root, label)), index);
}

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  gtk_init ();
  auto *host = GTK_WINDOW (gtk_window_new ());
  gtk_window_present (host);
  work_queue workers{ 2 };
  std::vector<version_id> tagged;
  {
    cases::write_chart (paths.home / "tagged.tif");
    cases::write_chart (paths.home / "plain.tif", 3);
    edit_events events;
    const photo_import photos[]{ prepare_import (paths.home / "tagged.tif"),
                                 prepare_import (paths.home / "plain.tif") };
    tagged = import_photos (store, events, photos);
    define_tags (store, events,
                 std::array{ tag_definition{ "hidden", true, true },
                             tag_definition{ "private tag", false, true },
                             tag_definition{ "section", true, false } });
    for (const auto *name : { "places|italy", "sea", "darktable|format|tif",
                              "hidden|secret", "private tag", "section|sea" })
      attach_tag (store, events, std::span (tagged).first (1), name);
  }
  std::atomic<int> drafts = 0, uploads = 0, albums = 0, secrets = 0;
  services external;
  external.draft = [&] (const auto &args, auto)
    {
      check (args[2] == "review" && args[4].starts_with ("two photos"));
      ++drafts;
      return handoff_status::unknown;
    };
  external.post = [&] (const fields &args, const upload *file,
                       std::stop_token) -> std::string
    {
      const auto &method = args.at ("method");
      if (method == "pwg.session.login")
        {
          check (args.at ("password") == "temporary");
          return R"({"stat":"ok"})";
        }
      if (method == "pwg.session.getStatus")
        return R"({"stat":"ok","result":{"pwg_token":"fixture"}})";
      if (method == "pwg.categories.getList")
        {
          ++albums;
          return R"({"stat":"ok","result":{"categories":[{"id":9,"name":"Trip","uppercats":"9","nb_images":2}]}})";
        }
      if (method == "pwg.categories.getImages")
        return R"({"stat":"ok","result":{"paging":{"count":0}}})";
      if (method == "pwg.images.addSimple")
        {
          check (file && args.at ("category") == "9"
                 && args.at ("level") == "8"
                 && args.contains ("tags") == !uploads);
          if (!uploads)
            check (args.at ("tags") == "italy,places,sea");
          ++uploads;
        }
      else
        check (method == "pwg.images.uploadCompleted"
               && args.at ("category_id") == "9");
      return R"({"stat":"ok","result":true})";
    };
  keyring vault
      = [&] (account_action action, const account &login, std::stop_token)
    {
      ++secrets;
      if (action == account_action::load)
        return std::vector<account>{ { "https://one.invalid", "ada", "other" },
                                     { "https://photos.invalid", "test",
                                       "temporary" } };
      check (login.server == "https://photos.invalid" && login.user == "test"
             && login.password == "temporary");
      return std::vector<account>{};
    };
  const auto open = [&] (const char *folder)
    {
      auto batch = cases::pictures (paths, folder);
      for (std::size_t i = 0; i < tagged.size (); ++i)
        batch.items[i].version = tagged[i];
      show (host, workers, paths.database, std::move (batch), external, vault);
      _wait ([] { return _window (); });
      auto *w = _window ();
      gtk_test_widget_wait_for_draw (w);
      return w;
    };

  auto *w = open ("cancel");
  _choose (w, "destination", 3);
  _click (w, "cancel");
  _wait ([] { return !_window (); });
  check (drafts == 0 && uploads == 0 && albums == 0 && secrets == 0);
  check (!std::filesystem::exists (paths.output / "cancel/test_two.png"));

  w = open ("web");
  gtk_editable_set_text (GTK_EDITABLE (_field (w, "title")), "photos");
  _click (w, "create gallery");
  _wait ([&] { return _has (w, "exported - index.html"); });
  _click (w, "close");

  w = open ("book");
  _choose (w, "destination", 1);
  gtk_editable_set_text (GTK_EDITABLE (_field (w, "title")), "yearbook");
  _click (w, "create book");
  _wait ([&] { return _has (w, "exported - main.tex"); });
  _click (w, "close");

  w = open ("mail");
  _choose (w, "destination", 2);
  gtk_editable_set_text (GTK_EDITABLE (_field (w, "subject")), "review");
  gtk_editable_set_text (GTK_EDITABLE (_field (w, "message")), "two photos");
  check (drafts == 0);
  gtk_check_button_set_active (
      _toggle (w, "fit attachments within 1536 pixels"), true);
  _click (w, "open mail draft");
  _wait ([&] { return _has (w, "mail draft - outcome unknown"); });
  check (drafts == 1 && unresolved_handoffs (store).size () == 1);
  _click (w, "close");

  w = open ("album");
  check (_has (w, "mail draft - outcome unknown") && drafts == 1);
  _click (w, "it completed");
  check (drafts == 1 && unresolved_handoffs (store).empty ());
  _choose (w, "destination", 3);
  auto *user = GTK_EDITABLE (_field (w, "user"));
  auto *password = GTK_ENTRY (_field (w, "password"));
  check (!gtk_entry_get_visibility (password));
  check (!secrets && !albums);
  _click (w, "load accounts");
  _wait ([&] { return _has (w, "saved accounts loaded"); });
  check (!g_strcmp0 (gtk_editable_get_text (user), "ada")
         && !g_strcmp0 (gtk_editable_get_text (GTK_EDITABLE (password)),
                        "other"));
  _choose (w, "saved account", 1);
  check (!g_strcmp0 (gtk_editable_get_text (user), "test"));
  _click (w, "save account");
  _wait ([&] { return _has (w, "account saved in the keyring"); });
  _click (w, "forget account");
  _wait ([&] { return _has (w, "account removed from the keyring"); });
  _click (w, "sign in and list albums");
  _wait ([&] { return _has (w, "album list refreshed"); });
  check (secrets == 3 && albums == 1 && !uploads);
  auto *album = GTK_DROP_DOWN (_field (w, "album"));
  check (gtk_drop_down_get_selected (album) == 1);
  gtk_editable_set_text (user, "other");
  check (gtk_drop_down_get_selected (album) == 0);
  check (!*gtk_editable_get_text (GTK_EDITABLE (password)));
  gtk_editable_set_text (GTK_EDITABLE (password), "temporary");
  _click (w, "sign in and list albums");
  _wait ([&]
           { return albums == 2 && gtk_drop_down_get_selected (album) == 1; });
  gtk_check_button_set_active (_toggle (w, "include non-internal tags"), true);
  _click (w, "upload to Piwigo");
  _wait ([&] { return _has (w, "finish album - accepted"); });
  check (uploads == 2 && drafts == 1);
  _click (w, "close");

  // canceling a window after acceptance cannot revoke the uploaded photo
  std::atomic_bool waiting = false, detached = false;
  const auto mock = external.post;
  external.post
      = [&] (const fields &args, const upload *file, std::stop_token stop)
    {
      if (!file)
        return mock (args, file, stop);
      ++uploads;
      std::mutex lock;
      std::unique_lock guard (lock);
      std::condition_variable_any wake;
      waiting = true;
      wake.wait_for (guard, stop, std::chrono::seconds (4),
                     [] { return false; });
      detached = stop.stop_requested ();
      throw std::runtime_error ("lost upload receipt");
    };
  w = open ("interrupted");
  _choose (w, "destination", 3);
  gtk_editable_set_text (GTK_EDITABLE (_field (w, "server")),
                         "photos.invalid");
  gtk_editable_set_text (GTK_EDITABLE (_field (w, "user")), "test");
  gtk_editable_set_text (GTK_EDITABLE (_field (w, "password")), "temporary");
  _click (w, "sign in and list albums");
  _wait ([&] { return _has (w, "album list refreshed"); });
  _click (w, "upload to Piwigo");
  _wait ([&] { return waiting.load (); });
  gtk_window_destroy (GTK_WINDOW (w));
  _wait ([&] { return detached.load (); });
  check (uploads == 3 && unresolved_handoffs (store).size () == 1);
  w = open ("review");
  check (_has (w, "upload photo - outcome unknown"));
  _click (w, "it completed");
  _click (w, "cancel");
  check (uploads == 3 && unresolved_handoffs (store).empty ());

  std::atomic<bool> entered = false, canceled = false;
  external.post = [&] (const fields &, const upload *,
                       std::stop_token stop) -> std::string
    {
      std::mutex mutex;
      std::condition_variable_any wake;
      std::unique_lock lock (mutex);
      entered = true;
      wake.wait_for (lock, stop, std::chrono::seconds (3),
                     [] { return false; });
      canceled = stop.stop_requested ();
      check_canceled (stop);
      return {};
    };
  vault = {};
  w = open ("pending");
  _choose (w, "destination", 3);
  check (_has (w, "desktop keyring unavailable"));
  gtk_editable_set_text (GTK_EDITABLE (_field (w, "user")), "test");
  gtk_editable_set_text (GTK_EDITABLE (_field (w, "server")),
                         "photos.invalid");
  gtk_editable_set_text (GTK_EDITABLE (_field (w, "password")), "temporary");
  _click (w, "sign in and list albums");
  _wait ([&] { return entered.load (); });
  gtk_window_destroy (host);
  _wait ([&] { return canceled.load () && !_window (); });
  workers.drain ();
  check (uploads == 3 && drafts == 1 && secrets == 3);
}
