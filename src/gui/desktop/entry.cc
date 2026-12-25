/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gui/desktop/theme.h"
#include "views/lighttable.hpp"

#include <glib/gi18n.h>
#include <clocale>
#include <cstdio>

namespace fs = std::filesystem;

struct desktop
{
  fs::path catalog;
  std::vector<fs::path> photos;
  std::unique_ptr<dt::lighttable> workspace;
  bool failed = false;
};

static void _startup(GtkApplication *, gpointer)
{
  const auto error = dt::apply_theme(gdk_display_get_default());
  if(!error.empty()) g_warning("%s", error.c_str());
}

static void _activate(GtkApplication *app, desktop *state)
{
  try
  {
    if(!state->workspace)
    {
      state->workspace = std::make_unique<dt::lighttable>(app, state->catalog);
      if(!state->photos.empty()) state->workspace->import_files(std::move(state->photos), true);
    }
    else gtk_window_present(state->workspace->window());
  }
  catch(const std::exception &error)
  {
    std::fprintf(stderr, "darktable: %s\n", error.what());
    state->failed = true;
    g_application_quit(G_APPLICATION(app));
  }
}

int main(int argc, char **argv)
{
  std::setlocale(LC_ALL, "");
  textdomain("darktable");
  g_set_application_name("darktable");
  desktop state;
  for(int i = 1; i < argc; ++i)
  {
    const std::string_view arg = argv[i];
    if(arg == "--catalog" && i + 1 < argc) state.catalog = argv[++i];
    else if(arg.starts_with("-"))
    {
      const bool help = arg == "--help" || arg == "-h";
      std::fputs(_("usage: darktable [--catalog FILE] [ORIGINAL ...]\n"), help ? stdout : stderr);
      return help ? 0 : 2;
    }
    else
    {
      // the desktop entry passes URIs (Exec=darktable %U)
      g_autoptr(GFile) file = g_file_new_for_commandline_arg(argv[i]);
      g_autofree char *path = g_file_get_path(file);
      if(!path)
      {
        std::fprintf(stderr, "darktable: %s: %s\n", argv[i], _("a local file is required"));
        return 2;
      }
      state.photos.emplace_back(path);
    }
  }
  if(state.catalog.empty())
  {
    state.catalog = fs::path(g_get_user_data_dir()) / "darktable" / "catalog.db";
    if(g_mkdir_with_parents(state.catalog.parent_path().c_str(), 0700))
    {
      std::perror("darktable");
      return 1;
    }
  }

  auto *application = gtk_application_new("org.darktable.darktable", G_APPLICATION_NON_UNIQUE);
  const char *close_keys[] = { "<Control>w", nullptr };
  gtk_application_set_accels_for_action(application, "window.close", close_keys);
  g_signal_connect(application, "startup", G_CALLBACK(_startup), nullptr);
  g_signal_connect(application, "activate", G_CALLBACK(_activate), &state);
  const int status = g_application_run(G_APPLICATION(application), 1, argv);
  state.workspace.reset();
  g_object_unref(application);
  return state.failed ? 1 : status;
}
