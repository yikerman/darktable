/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <gtk/gtk.h>

namespace dt
{
GtkStringList *metadata_variables (GtkWindow *window);
// mount the entry inside a GtkOverlay in its GtkWindow
void complete_variables (GtkEntry *entry);
}
