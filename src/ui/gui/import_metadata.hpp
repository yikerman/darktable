/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/jobs/export_batch.h"
#include "session/jobs/film_jobs.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/transfer.h"
#include "ui/gui/settings.hpp"
#include <array>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
class work_queue;
namespace files
{
class profile_library;
inline const setting<bool> allow_lab_output{
  "color", "allow_lab_output", N_ ("allow XYZ color space as output")
};
void compact (GtkBox *body, bool inline_fields = false);
GtkBox *group (GtkBox *parent, const char *label, bool expanded = false);
}

struct panel_instance;
void show_import (desk &owner, bool copy, local_files preselected = {});
void import_parameters (desk &owner, panel_instance &panel);
namespace ingest
{
inline const setting<bool> recursive{ "ui_last", "import_recursive",
                                      N_ ("recursive directory") };
inline const setting<bool> raw_only{ "ui_last", "import_ignore_nonraws",
                                     N_ ("ignore non-raw images") };
inline const setting<bool> select_new{ "ui_last", "import_select_new",
                                       N_ ("select only new images"), true };
inline const setting<bool> keep_name{ "session", "use_filename",
                                      N_ ("keep original filename") };
inline const setting<std::string> base{ .group = "session",
                                        .key = "base_directory_pattern",
                                        .label
                                        = N_ ("base filmroll's directory"),
                                        .initial
                                        = "$(PICTURES_FOLDER)/Darktable",
                                        .first_run = welcome_page::directory };
inline const setting<std::string> folder{ "session", "sub_directory_pattern",
                                          N_ ("filmroll name"),
                                          "$(YEAR)$(MONTH)$(DAY)_$(JOBCODE)" };
inline const setting<std::string> filename{
  "session", "filename_pattern", N_ ("file naming pattern"),
  "$(YEAR)$(MONTH)$(DAY)_$(SEQUENCE).$(FILE_EXTENSION)"
};

class copy_controls
{
public:
  copy_controls (GtkBox *box, settings_store &settings);
  void apply (import_options &options) const;
  void remember (const import_options &options) const;
  bool repeat () const;
  std::array<GtkEntry *, 5>
  entries () const
  {
    return { job_name, override_time, root, pattern, name };
  }

private:
  settings_store &settings;
  GtkEntry *job_name, *override_time, *root, *pattern, *name;
  GtkCheckButton *original, *keep;
  gtk::connection expanded;
};

void select_files (GtkSelectionModel *selection,
                   const std::function<bool (guint)> &include);
bool selection_summary (GtkLabel *summary, GtkSelectionModel *selection);

void apply_parameters (const settings_store &settings,
                       import_options &options);

std::pair<GtkWidget *, std::filesystem::path>
import_places (settings_store &settings, std::filesystem::path selected,
               std::function<void (std::filesystem::path)> browse);
void browser (desk &owner, bool copy, local_files preselected);
}

using export_reader = std::function<export_settings ()>;
// the filename chooser needs an enclosing GtkOverlay in its GtkWindow
export_reader
export_controls (GtkBox *parent, const export_settings &defaults,
                 bool allow_xyz, const std::vector<std::string> &styles,
                 work_queue &workers,
                 std::shared_ptr<files::profile_library> installed,
                 std::function<void ()> changed = {});
}
