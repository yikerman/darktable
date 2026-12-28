/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/welcome.hpp"
#include "catalog/retention.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/preferences.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <cmath>
#include <format>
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

startup_window
show_startup_splash (GtkApplication *app, const settings_store &settings,
                     const char *version, bool force)
{
  if (!force && !settings.get (show_splash_screen))
    return {};

  const auto error = apply_theme (gdk_display_get_default ());
  if (!error.empty ())
    g_warning ("%s", error.c_str ());

  startup_window window (
      g_object_ref (open_window (app, _ ("darktable starting"))));
  gtk_widget_add_css_class (GTK_WIDGET (window.get ()), "startup-splash");
  gtk_window_set_decorated (window.get (), false);
  gtk_window_set_resizable (window.get (), false);
  gtk_window_set_deletable (window.get (), false);
  gtk::on (window.get (), "close-request", [] { return true; });
  gtk_window_set_default_size (window.get (), 720, -1);

  auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *header = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 25));
  gtk_widget_add_css_class (GTK_WIDGET (header), "splash-heading");
  const auto picture = [] (const char *resource, int width)
    {
      auto *widget = gtk_picture_new_for_resource (resource);
      auto *paintable = gtk_picture_get_paintable (GTK_PICTURE (widget));
      const auto height = static_cast<int> (std::lround (
          width / gdk_paintable_get_intrinsic_aspect_ratio (paintable)));
      // keep the svg intrinsic size out of the layout without resampling it
      auto *frame = GTK_OVERLAY (gtk_overlay_new ());
      gtk_widget_set_size_request (GTK_WIDGET (frame), width, height);
      gtk_widget_set_halign (GTK_WIDGET (frame), GTK_ALIGN_START);
      gtk_overlay_add_overlay (frame, widget);
      return GTK_WIDGET (frame);
    };
  auto *logo = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  gtk_box_append (logo, picture (seasonal_logo_resource (), 150));
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  const auto years = std::format ("© 2009-{}", g_date_time_get_year (now));
  auto *copyright = gtk_label_new (years.c_str ());
  gtk_widget_add_css_class (copyright, "splash-copyright");
  gtk_box_append (logo, copyright);
  gtk_box_append (header, GTK_WIDGET (logo));
  auto *title = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_widget_set_valign (GTK_WIDGET (title), GTK_ALIGN_CENTER);
  gtk_box_append (title, picture ("/org/darktable/themes/darktable.svg", 320));
  auto *number = gtk_label_new (version);
  gtk_widget_add_css_class (number, "splash-version");
  gtk_widget_set_halign (number, GTK_ALIGN_START);
  gtk_box_append (title, number);
  gtk_box_append (header, GTK_WIDGET (title));
  gtk_box_append (body, GTK_WIDGET (header));

  auto *description = gtk_label_new (
      _ ("photography workflow application\nand RAW developer"));
  gtk_widget_add_css_class (description, "splash-description");
  gtk_widget_set_halign (description, GTK_ALIGN_START);
  gtk_box_append (body, description);
  gtk_box_append (body, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));

  auto *message = gtk_label_new (_ ("opening image library"));
  gtk_widget_add_css_class (message, "splash-progress");
  gtk_widget_set_halign (message, GTK_ALIGN_START);
  gtk_box_append (body, message);
  gtk_window_set_child (window.get (), GTK_WIDGET (body));
  gtk_window_present (window.get ());
  return window;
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
  startup_window splash;
  gtk::source first_frame{};
  gtk::wakeup finished{ [this]
                          {
                            // the next step can prepare another catalog
                            const auto self
                                = gtk::detach<preparation> (app.get ());
                            splash.reset ();
                            ready (result.value ().get ());
                          } };
  // nobody needs to see a quick one
  gtk::source patience{};

  preparation (GtkApplication *app, std::function<void (std::string)> ready,
               startup_window splash)
      : app (app), ready (std::move (ready)), splash (std::move (splash))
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
  start (const fs::path &catalog)
  {
    result
        = worker.submit ([catalog] (std::stop_token)
                           { return _collect (catalog); }, finished.remote ());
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
                 std::function<void (std::string)> ready,
                 startup_window splash)
{
  auto &w = gtk::attach<preparation> (app, app, std::move (ready),
                                      std::move (splash));
  if (w.splash)
    {
      // give a fast open a frame to paint before completion can destroy it
      gtk::each_frame (GTK_WIDGET (w.splash.get ()),
                       [&w, catalog]
                         {
                           w.first_frame = gtk::idle (
                               [&w, catalog] { w.start (catalog); });
                           return false;
                         });
    }
  else
    {
      w.patience = gtk::after (400, [&w] { w.show (); });
      w.start (catalog);
    }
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
