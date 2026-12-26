/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/preferences_dialogs.hpp"

#include <glib/gi18n.h>

namespace dt
{
void
show_import (GtkWindow *parent, const import_options &defaults, bool copy,
             std::function<void (local_files, import_options)> submit)
{
  using namespace files;
  form dialog (parent, copy ? _ ("copy & import") : _ ("import photographs"));
  auto *options = section (dialog.body, _ ("source"));
  auto *recursive
      = toggle (options, _ ("include subfolders"), defaults.recursive);
  auto *ignore = toggle (options, _ ("ignore JPEG files in folders"),
                         defaults.ignore_jpeg);
  auto *destination
      = copy ? path (options, _ ("copy to folder"), file_choice::folder, {})
             : nullptr;
  auto *metadata = section (dialog.body, _ ("metadata for new originals"));
  metadata_inputs fields (metadata, defaults.metadata);

  const auto choose = [=] (file_choice type)
    {
      import_options settings{ defaults.output, fields.get (),
                               read (recursive), read (ignore) };
      if (destination)
        {
          settings.copy_to = read (destination);
          std::error_code error;
          if (!std::filesystem::is_directory (settings.copy_to, error))
            {
              dialog.error (_ ("select an existing destination folder"));
              return;
            }
          settings.copy_to = std::filesystem::absolute (settings.copy_to);
        }
      choose_files (GTK_WIDGET (dialog.window), type, _ ("choose photographs"),
                    [=] (file_reply reply)
                      {
                        if (!reply.error.empty ())
                          {
                            dialog.error (reply.error.c_str ());
                            return;
                          }
                        if (reply.paths.empty ())
                          return;
                        try
                          {
                            submit (std::move (reply.paths), settings);
                          }
                        catch (const std::exception &error)
                          {
                            dialog.error (error.what ());
                            return;
                          }
                        gtk_window_destroy (dialog.window);
                      });
    };
  button (dialog.buttons, _ ("choose folder"),
          [=] { choose (file_choice::folder); });
  auto *open = button (dialog.buttons, _ ("choose files"),
                       [=] { choose (file_choice::open_many); });
  gtk_widget_add_css_class (open, "suggested-action");
  gtk_window_present (dialog.window);
}
}
