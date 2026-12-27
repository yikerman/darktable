/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/jobs/export_batch.h"
#include "session/jobs/film_jobs.hpp"
#include "ui/gui/desktop/transfer.h"
#include "ui/gui/settings.hpp"
#include <glib/gi18n.h>

namespace dt
{
namespace files
{
inline const setting<bool> allow_lab_output{
  "color", "allow_lab_output", N_ ("allow XYZ color space as output")
};
void compact (GtkBox *body, bool inline_fields = false);
GtkBox *group (GtkBox *parent, const char *label, bool expanded = false);
}

void show_import (GtkWindow *parent, const import_options &defaults, bool copy,
                  std::function<void (local_files, import_options)> submit);
using export_reader = std::function<export_settings ()>;
export_reader export_controls (GtkBox *parent, const export_settings &defaults,
                               bool allow_xyz,
                               const std::vector<std::string> &styles,
                               std::function<void ()> changed = {});
}
