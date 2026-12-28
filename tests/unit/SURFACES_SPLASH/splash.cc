/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "../support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/welcome.hpp"

#include <cstdio>
#include <fstream>
#include <stdexcept>

static void
_require (bool condition, const char *message)
{
  if (!condition)
    throw std::runtime_error (message);
}

int
main ()
{
  try
    {
      const dt::cases::profile profile;
      dt::settings_store settings (profile.config / "desktop-gtk4.ini");
      auto app = dt::gtk::owned<GtkApplication> (gtk_application_new (
          "org.darktable.SplashTest", G_APPLICATION_NON_UNIQUE));
      _require (g_application_register (G_APPLICATION (app.get ()), nullptr,
                                        nullptr),
                "cannot register test application");

      for (bool force : { false, true })
        {
          auto splash
              = dt::show_startup_splash (app.get (), settings, "test", force);
          _require (bool (splash),
                    force
                        ? "forced startup splash must override the preference"
                        : "the startup splash must default to visible");
          _require (gtk_widget_get_mapped (GTK_WIDGET (splash.get ())),
                    "the startup splash must be mapped");
          _require (!gtk_window_get_decorated (splash.get ())
                        && !gtk_window_get_resizable (splash.get ()),
                    "the startup splash must be undecorated and fixed-size");
          if (force)
            std::ofstream (profile.database) << "invalid catalog";
          bool closed_at_ready = false;
          std::optional<std::string> result;
          dt::prepare_catalog (
              app.get (), profile.database,
              [&] (std::string notice)
                {
                  closed_at_ready = !gtk_application_get_windows (app.get ());
                  result = std::move (notice);
                },
              std::move (splash));
          while (!result)
            g_main_context_iteration (nullptr, true);
          _require (
              closed_at_ready,
              "catalog preparation must destroy the splash before ready");
          _require (result->empty () != force,
                    force ? "the invalid catalog must produce a warning"
                          : "the empty catalog must open without a warning");
          settings.override ("ui/show_splash_screen=false");
          _require (!dt::show_startup_splash (app.get (), settings, "test"),
                    "the startup splash must respect the preference");
        }
    }
  catch (const std::exception &error)
    {
      std::fprintf (stderr, "%s\n", error.what ());
      return 1;
    }
}
