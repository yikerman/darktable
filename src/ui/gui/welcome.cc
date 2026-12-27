/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/welcome.hpp"
#include "catalog/retention.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/preferences.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <sstream>

namespace dt
{
namespace fs = std::filesystem;

std::vector<fs::path>
known_catalogs (const settings_store &settings)
{
  std::vector<fs::path> list;
  std::istringstream lines (settings.text ("catalogs", "recent"));
  for (std::string line; std::getline (lines, line);)
    if (std::error_code error; fs::is_regular_file (line, error))
      list.emplace_back (line);
  return list;
}

void
remember_catalog (settings_store &settings, const fs::path &catalog)
{
  auto list = known_catalogs (settings);
  const auto path = fs::absolute (catalog).lexically_normal ();
  std::erase (list, path);
  list.insert (list.begin (), path);
  std::string text;
  for (std::size_t i = 0; i < std::min<std::size_t> (list.size (), 10); ++i)
    text += list[i].string () + "\n";
  settings.set_text ("catalogs", "recent", text);
}

static std::string
_collect (const fs::path &catalog)
{
  const auto failed = [] (const std::exception &error)
    {
      return std::string (_ ("superseded edits were not removed")) + " - "
             + error.what ();
    };
  std::error_code missing;
  if (!fs::file_size (catalog, missing) || missing)
    return {};
  try
    {
      {
        auto store = catalog_store::maintenance (catalog);
        edit_events events;
        if (!recover_file_ops (store, events).empty ())
          return _ ("file operations need attention");
      }
      collect_unreachable (catalog, {});
    }
  catch (const catalog_error &error)
    {
      // another window has the catalog open, and with it perhaps some of the
      // edits
      if (!error.busy ())
        return failed (error);
    }
  catch (const std::exception &error)
    {
      return failed (error);
    }
  return {};
}

namespace
{
// keeps the application running, which owns it
struct preparation
{
  gtk::weak<GtkApplication> app;
  std::function<void (std::string)> ready;
  work_queue worker{ 1 };
  std::optional<job<std::string>> result{};
  gtk::weak<GtkWindow> window{};
  gtk::wakeup finished{ [this]
                          {
                            // the next step can prepare another catalog
                            const auto self
                                = gtk::detach<preparation> (app.get ());
                            ready (result.value ().get ());
                          } };
  // nobody needs to see a quick one
  gtk::source patience{ gtk::after (400, [this] { show (); }) };

  preparation (GtkApplication *app, std::function<void (std::string)> ready)
      : app (app), ready (std::move (ready))
  {
    g_application_hold (G_APPLICATION (app));
  }
  ~preparation ()
  {
    if (window)
      gtk_window_destroy (window.get ());
    if (app)
      g_application_release (G_APPLICATION (app.get ()));
  }

  void
  show ()
  {
    window = open_window (app.get (), "darktable");
    gtk_window_set_default_size (window.get (), 360, 120);
    gtk_window_set_deletable (window.get (), false);
    gtk_window_set_child (window.get (),
                          gtk_label_new (_ ("preparing the catalog")));
    gtk_window_present (window.get ());
  }
};
}

void
prepare_catalog (GtkApplication *app, const fs::path &catalog,
                 std::function<void (std::string)> ready)
{
  auto &w = gtk::attach<preparation> (app, app, std::move (ready));
  w.result = w.worker.submit ([catalog] (std::stop_token)
                                { return _collect (catalog); },
                              w.finished.remote ());
}

void
choose_catalog (GtkApplication *app, GtkWindow *parent,
                const settings_store &settings,
                std::function<void (fs::path)> open,
                std::function<void ()> dismissed)
{
  files::form dialog (parent, _ ("choose a catalog"));
  if (app)
    gtk_window_set_application (dialog.window, app);
  const auto answered = std::make_shared<bool> (false);
  const auto choose = [=] (const fs::path &path)
    {
      *answered = true;
      gtk_window_destroy (dialog.window);
      open (path);
    };
  auto *list = files::section (dialog.body, _ ("catalogs"));
  for (const auto &path : known_catalogs (settings))
    {
      g_autofree char *name = g_filename_display_name (path.c_str ());
      files::button (list, name, [=] { choose (path); });
    }
  const auto ask_file = [=] (file_choice kind, const char *title)
    {
      choose_files (GTK_WIDGET (dialog.window), kind, title,
                    [=] (file_reply reply)
                      {
                        if (!reply.error.empty ())
                          dialog.error (reply.error.c_str ());
                        if (reply.paths.empty ())
                          return;
                        const auto &path = reply.paths.front ();
                        if (kind == file_choice::save && fs::exists (path))
                          dialog.error (_ ("choose the name of a new file"));
                        else
                          choose (path);
                      });
    };
  files::button (dialog.buttons, _ ("open another"),
                 [=] { ask_file (file_choice::open, _ ("open a catalog")); });
  files::button (dialog.buttons, _ ("create"), [=]
                   { ask_file (file_choice::save, _ ("create a catalog")); });
  gtk::on (dialog.window, "destroy",
           [answered, dismissed = std::move (dismissed)]
             {
               if (!*answered && dismissed)
                 dismissed ();
             });
  gtk_window_present (dialog.window);
}

namespace parts
{
extern const part catalogs{
  .actions = { { "catalogs",
                 N_ ("catalogs"),
                 [] (const action_call &c)
                   {
                     choose_catalog (nullptr, c.host.window (),
                                     c.host.settings (),
                                     c.host.opened ().reopen);
                   },
                 {},
                 {},
                 action_place::menu,
                 85,
                 [] (const action_call &c)
                   { return bool (c.host.opened ().reopen); } } }
};
}

// asked once. closing the window keeps the defaults
static std::shared_ptr<void>
_welcome (desk &d)
{
  auto &settings = d.settings ();
  if (settings.text ("ui", "welcomed") == "1")
    return {};
  settings.set_text ("ui", "welcomed", "1");
  settings.save ();

  files::form dialog (d.window (), _ ("welcome to darktable"));
  const auto note = [&] (const char *text)
    {
      auto *label = GTK_LABEL (gtk_label_new (text));
      gtk_label_set_wrap (label, true);
      gtk_label_set_xalign (label, 0);
      gtk_box_append (dialog.body, GTK_WIDGET (label));
    };
  note (_ ("you can change all of this later in the preferences"));
  std::vector<any_setting> asked;
  for (const auto *p : d.opened ().parts)
    for (const auto &group : p->settings)
      for (const auto &value : group.values)
        if (std::visit ([] (const auto *v) { return v->first_run; }, value))
          asked.push_back (value);
  auto store = edit_settings (dialog.body, asked, settings);
  g_autofree char *path
      = g_filename_display_name (d.opened ().catalog.c_str ());
  note ((std::string (_ ("the catalog with your edits is")) + " " + path)
            .c_str ());
  files::button (dialog.body, _ ("user manual"), [&d] { d.help (); });
  dialog.accept (_ ("start"), [&d, store = std::move (store)]
                   { d.change_settings (store); });
  return {};
}

namespace parts
{
extern const part welcome{ .start = _welcome };
}
}
