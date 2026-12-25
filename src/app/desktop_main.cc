/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/theme.h"
#include "ui/gui/view_router.hpp"
#include "ui/gui/welcome.hpp"
#include "ui/libs/file_jobs.hpp"

#include <clocale>
#include <cstdio>
#include <glib/gi18n.h>

namespace fs = std::filesystem;

struct desktop
{
  GtkApplication *app = nullptr;
  std::optional<dt::settings_store> settings{};
  fs::path catalog{};
  std::vector<fs::path> photos{};
  std::unique_ptr<dt::desk> desk{};
  bool failed = false;

  void open (const fs::path &path);
  void
  fail (const fs::path &path, const std::exception &error)
  {
    if (desk)
      {
        desk->report (error.what (), dt::severity::error);
        return;
      }
    std::fprintf (stderr, "darktable: %s: %s\n", path.c_str (), error.what ());
    failed = true;
  }
  // the caller can be an action of the catalog that closes
  void
  reopen (fs::path path)
  {
    struct request
    {
      desktop *state;
      fs::path path;
    };
    g_idle_add_once (
        [] (gpointer data)
          {
            std::unique_ptr<request> r (static_cast<request *> (data));
            r->state->desk->leave ([state = r->state, path = r->path]
                                     { state->open (path); });
          },
        new request{ this, std::move (path) });
  }
};

void
desktop::open (const fs::path &path)
{
  try
    {
      fs::create_directories (fs::absolute (path).parent_path ());
      if (desk)
        {
          dt::catalog_store probe (path);
        } // keep the present one if this cannot be opened
    }
  catch (const std::exception &error)
    {
      fail (path, error);
      return;
    }
  // its lock would keep the preparation out. hold the application without a
  // window
  g_application_hold (G_APPLICATION (app));
  desk.reset ();
  dt::prepare_catalog (
      app, path,
      [this, path] (std::string notice)
        {
          try
            {
              desk = std::make_unique<dt::desk> (
                  app,
                  dt::desk::options{ path, *settings, dt::desktop_parts (),
                                     [this] (fs::path next)
                                       { reopen (std::move (next)); },
                                     std::move (notice) });
              remember_catalog (*settings, path);
              settings->save ();
              if (!photos.empty ())
                import_files (*desk, std::exchange (photos, {}), true);
            }
          catch (const std::exception &error)
            {
              fail (path, error);
            }
        });
  g_application_release (G_APPLICATION (app));
}

static void
_activate (GtkApplication *app, desktop *state)
{
  if (state->desk)
    {
      gtk_window_present (state->desk->window ());
      return;
    }
  state->app = app;
  const auto known = known_catalogs (*state->settings);
  if (!state->catalog.empty ())
    state->open (state->catalog);
  else if (known.size () > 1)
    {
      const auto error = dt::apply_theme (gdk_display_get_default ());
      if (!error.empty ())
        g_warning ("%s", error.c_str ());
      choose_catalog (app, nullptr, *state->settings,
                      [state] (const fs::path &path) { state->open (path); });
    }
  else
    state->open (known.empty () ? fs::path (g_get_user_data_dir ())
                                      / "darktable" / "catalog.db"
                                : known.front ());
}

int
main (int argc, char **argv)
{
  std::setlocale (LC_ALL, "");
  textdomain ("darktable");
  g_set_application_name ("darktable");
  desktop state;
  auto config = fs::path (g_get_user_config_dir ()) / "darktable";
  std::vector<std::string> overrides;
  for (int i = 1; i < argc; ++i)
    {
      const std::string_view arg = argv[i];
      if (arg == "--version")
        {
          std::puts ("darktable " DT_VERSION);
          return 0;
        }
      if (arg == "--catalog" && i + 1 < argc)
        state.catalog = argv[++i];
      else if (arg == "--configdir" && i + 1 < argc)
        config = argv[++i];
      else if (arg == "--conf" && i + 1 < argc)
        overrides.emplace_back (argv[++i]);
      else if (arg.starts_with ("-"))
        {
          const bool help = arg == "--help" || arg == "-h";
          std::fputs (
              _ ("usage: darktable [OPTION ...] [ORIGINAL ...]\n"
                 "  --catalog FILE          open or create this catalog\n"
                 "  --configdir DIRECTORY   read and store the preferences "
                 "here\n"
                 "  --conf GROUP/KEY=VALUE  change a preference for this run\n"
                 "  --version\n"),
              help ? stdout : stderr);
          return help ? 0 : 2;
        }
      else
        {
          // the desktop entry passes URIs (Exec=darktable %U)
          g_autoptr (GFile) file = g_file_new_for_commandline_arg (argv[i]);
          g_autofree char *path = g_file_get_path (file);
          if (!path)
            {
              std::fprintf (stderr, "darktable: %s: %s\n", argv[i],
                            _ ("a local file is required"));
              return 2;
            }
          state.photos.emplace_back (path);
        }
    }
  state.settings.emplace (config / "desktop-gtk4.ini");
  try
    {
      for (const auto &text : overrides)
        state.settings->override (text);
    }
  catch (const std::exception &error)
    {
      std::fprintf (stderr, "darktable: %s\n", error.what ());
      return 2;
    }

  auto *application = gtk_application_new ("org.darktable.darktable",
                                           G_APPLICATION_NON_UNIQUE);
  const char *close_keys[] = { "<Control>w", nullptr };
  gtk_application_set_accels_for_action (application, "window.close",
                                         close_keys);
  g_signal_connect (application, "activate", G_CALLBACK (_activate), &state);
  const int status = g_application_run (G_APPLICATION (application), 1, argv);
  state.desk.reset ();
  g_object_unref (application);
  return state.failed ? 1 : status;
}
