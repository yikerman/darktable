/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <gtk/gtk.h>

#include <filesystem>
#include <vector>

namespace dt::chart
{
GtkWindow *open_editor (GtkApplication *app,
                        std::vector<std::filesystem::path> files = {},
                        bool lab_pfm = false);
}
