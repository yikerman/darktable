/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/chart/tool.h"

#ifdef DT_CHART_DESKTOP
#include "ui/chart/editor.h"
#include "ui/gui/desktop/theme.h"
#endif

#include <charconv>
#include <clocale>
#include <fstream>
#include <glib/gi18n.h>
#include <iostream>

namespace
{
using namespace dt::chart;

struct arguments
{
  std::vector<std::filesystem::path> files;
  bool lab_pfm = false;
};

int
_usage (bool help)
{
  auto &out = help ? std::cout : std::cerr;
  out << _ ("usage: darktable-chart --csv MEASUREMENTS COUNT CALIBRATION\n"
            "       darktable-chart [--lab-pfm] --measure IMAGE LAYOUT "
            "[REFERENCE] MEASUREMENTS\n");
#ifdef DT_CHART_DESKTOP
  out << _ (
      "       darktable-chart [--lab-pfm] [IMAGE [LAYOUT [REFERENCE]]]\n");
#endif
  return help ? 0 : 2;
}
}

int
main (int argc, char **argv)
{
  std::setlocale (LC_ALL, "");
  textdomain ("darktable");
  try
    {
      arguments args;
      for (int i = 1; i < argc; ++i)
        {
          const std::string_view arg (argv[i]);
          if (arg == "--help" || arg == "-h")
            return _usage (true);
          if (arg == "--lab-pfm")
            args.lab_pfm = true;
          else if (arg == "--measure" && args.files.empty ()
                   && (argc - i == 4 || argc - i == 5))
            {
              for (int j = i + 1; j < argc - 1; ++j)
                args.files.emplace_back (argv[j]);
              save (measure (open (args.files, args.lab_pfm)), argv[argc - 1]);
              return 0;
            }
          else if (arg == "--csv" && i == 1 && argc == 5)
            {
              const std::string_view count (argv[3]);
              unsigned n;
              const auto end = count.data () + count.size ();
              const auto number = std::from_chars (count.data (), end, n);
              if (number.ec != std::errc{} || number.ptr != end || n < 3
                  || n > 49)
                return _usage (false);
              std::ifstream stream (argv[2]);
              save (fit (read_csv (stream), n), argv[4]);
              return 0;
            }
          else if (arg.starts_with ("-") || args.files.size () == 3)
            return _usage (false);
          else
            args.files.emplace_back (arg);
        }
#ifdef DT_CHART_DESKTOP
      auto *app = gtk_application_new ("org.darktable.Chart",
                                       G_APPLICATION_NON_UNIQUE);
      const char *close_keys[] = { "<Control>w", nullptr };
      gtk_application_set_accels_for_action (app, "window.close", close_keys);
      g_signal_connect (app, "startup",
                        G_CALLBACK (+[] (GtkApplication *, gpointer)
                                      {
                                        const auto error = dt::apply_theme (
                                            gdk_display_get_default ());
                                        if (!error.empty ())
                                          std::cerr << error << '\n';
                                      }),
                        nullptr);
      g_signal_connect (
          app, "activate",
          G_CALLBACK (+[] (GtkApplication *shown, arguments *args)
                        { open_editor (shown, args->files, args->lab_pfm); }),
          &args);
      const int result = g_application_run (G_APPLICATION (app), 1, argv);
      g_object_unref (app);
      return result;
#else
      return _usage (false);
#endif
    }
  catch (const std::exception &error)
    {
      std::cerr << "darktable-chart: " << error.what () << '\n';
      return 1;
    }
}
