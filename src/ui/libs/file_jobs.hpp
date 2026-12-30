/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/jobs/film_jobs.hpp"
#include "ui/gui/view_router.hpp"

namespace dt
{
// a single original can be opened in the darkroom once it is imported
void import_files (desk &owner, std::vector<std::filesystem::path> files,
                   const import_options &settings, bool edit_single = false);
void import_files (desk &owner, std::vector<std::filesystem::path> files,
                   bool edit_single = false);
void import_drop (desk &owner, std::vector<std::filesystem::path> files,
                  GtkWidget *surface);
}
