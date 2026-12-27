/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/catalog_history.hpp"

#include <functional>
#include <gtk/gtk.h>

namespace dt
{
// the panel owns pending edits and forgets them on unmap. refresh after
// changing the selection.
GtkWidget *metadata_panel (catalog_store &store, edit_events &events,
                           browse_session &browse, catalog_history &history,
                           std::function<browse_targets ()> targets,
                           std::function<void (std::string)> report = {});
void refresh_metadata (GtkWidget *panel);
}
