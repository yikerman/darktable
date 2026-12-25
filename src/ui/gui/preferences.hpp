/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/jobs/film_jobs.hpp"
#include "ui/gui/settings.hpp"

namespace dt
{
import_options import_defaults(const settings_store &settings);

// one page with a section for each group
void show_preferences(desk &owner);
// controls for the values, without a dialog. the result stores them
std::function<void(settings_store &)> edit_settings(GtkBox *body, const std::vector<any_setting> &values,
                                                    const settings_store &current);
}
