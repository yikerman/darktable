/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/jobs/export_batch.h"
#include "session/jobs/film_jobs.hpp"
#include "ui/gui/desktop/transfer.h"

namespace dt
{
namespace files
{
void compact (GtkBox *body);
GtkBox *group (GtkBox *parent, const char *label, bool expanded = false);
}

void show_import (GtkWindow *parent, const import_options &defaults, bool copy,
                  std::function<void (local_files, import_options)> submit);
enum class export_destination
{
  disk,
  web,
  latex,
  email,
  piwigo
};
void
show_export (GtkWindow *parent, const export_settings &defaults,
             std::function<void (export_settings, export_destination)> submit);
}
