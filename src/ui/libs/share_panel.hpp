/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/storage/share.hpp"
#include "ui/gui/import_metadata.hpp"
#include <gtk/gtk.h>

namespace dt::share
{
void show (GtkWindow *parent, work_queue &workers,
           std::filesystem::path database, photo_batch batch,
           services external = {}, keyring vault = desktop_keyring (),
           export_destination initial = export_destination::web);
}
