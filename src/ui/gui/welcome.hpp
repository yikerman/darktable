/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/settings.hpp"

namespace dt
{
// catalogs opened before, the last one first. files that are gone are left out
std::vector<std::filesystem::path>
known_catalogs (const settings_store &settings);
void remember_catalog (settings_store &settings,
                       const std::filesystem::path &catalog);

// remove what automatic saving superseded, on a worker. to be called each time
// before the catalog is opened: only then nothing can refer to it. a window
// appears if it takes long. ready gets the reason if it failed, which does not
// keep the catalog from opening
void prepare_catalog (GtkApplication *app,
                      const std::filesystem::path &catalog,
                      std::function<void (std::string)> ready);

// known catalogs, another file or a new one. dismissed runs if the window is
// closed
void choose_catalog (GtkApplication *app, GtkWindow *parent,
                     const settings_store &settings,
                     std::function<void (std::filesystem::path)> open,
                     std::function<void ()> dismissed = {});
}
