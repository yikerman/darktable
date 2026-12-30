/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/view_router.hpp"
#include "ui/gui/welcome.hpp"
#include "ui/libs/file_jobs.hpp"

#include <clocale>
#include <cstdio>
#include <glib/gi18n.h>
#include <system_error>

namespace fs = std::filesystem;

struct desktop
{
  GtkApplication *app = nullptr;
  std::optional<dt::settings_store> settings{};
  fs::path catalog{};
  std::vector<fs::path> photos{};
  std::optional<dt::desk::opening> initial{};
  std::unique_ptr<dt::desk> desk{};
  bool failed = false;
  bool starting = true, preparing = false;
  dt::gtk::source switching{};

  void open (const fs::path &path);
  void prepare (const fs::path &path);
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
    switching = dt::gtk::idle (
        [this, path = std::move (path)]
          {
            if (desk && desk->window ())
              open (path);
          });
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
  if (desk)
    return desk->leave (
        [this, path]
          {
            // release the old catalog lock before preparing the next one
            desk.reset ();
            prepare (path);
          });
  prepare (path);
}

void
desktop::prepare (const fs::path &path)
{
  preparing = true;
  const bool startup = std::exchange (starting, false);
  dt::prepare_catalog (
      app, path,
      [this, path, startup] (std::string notice)
        {
          preparing = false;
          try
            {
              desk = std::make_unique<dt::desk> (
                  app,
                  dt::desk::options{
                      path, *settings, dt::desktop_parts (),
                      [this] (fs::path next) { reopen (std::move (next)); },
                      std::move (notice), startup,
                      g_application_get_dbus_connection (G_APPLICATION (app)),
                      std::exchange (initial, {}) });
              remember_catalog (*settings, path);
              settings->save ();
              if (!photos.empty ())
                import_files (*desk, std::exchange (photos, {}),
                              desk->loading_original ());
            }
          catch (const std::exception &error)
            {
              fail (path, error);
            }
        },
      startup ? dt::show_startup_splash (app, *settings, DT_VERSION)
              : dt::startup_window{});
}

static void
_activate (GtkApplication *app, desktop *state)
{
  if (state->preparing)
    return;
  if (state->desk)
    {
      if (auto *window = state->desk->window ())
        gtk_window_present (window);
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
  if (!state.photos.empty ())
    {
      const auto &first = state.photos.front ();
      std::error_code error;
      const bool folder = fs::is_directory (first, error);
      auto roll = fs::weakly_canonical (folder ? first : first.parent_path (),
                                        error);
      if (!folder && state.photos.size () == 1)
        state.initial = dt::desk::opening{ std::move (roll),
                                           dt::desk::opening::darkroom };
      else if (!error)
        state.initial = dt::desk::opening{ std::move (roll) };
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
  dt::gtk::on (application, "activate",
               [&state] (GtkApplication *app) { _activate (app, &state); });
  const int status = g_application_run (G_APPLICATION (application), 1, argv);
  state.desk.reset ();
  g_object_unref (application);
  return state.failed ? 1 : status;
}
