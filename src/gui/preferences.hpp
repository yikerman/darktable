/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/dispatch.h"
#include "gui/desktop/theme.h"
#include "gui/import_metadata.hpp"

namespace dt
{
struct desktop_preferences
{
  import_options imports{};
  execution_options execution{};
  bound_target monitor = bind_target({DT_COLORSPACE_LIN_REC709, "", DT_INTENT_RELATIVE_COLORIMETRIC,
                                      0, DT_HDR_REFERENCE_WHITE_NITS});
  theme_settings theme{};
  int slideshow_delay = 5;
};

desktop_preferences load_preferences();
void save_preferences(const desktop_preferences &preferences);
void show_preferences(GtkWindow *parent, const desktop_preferences &preferences,
                      std::function<void(desktop_preferences)> apply);
}
