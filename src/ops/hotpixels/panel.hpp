/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/libs/modulegroups.hpp"

namespace dt::ops
{
panel_content hotpixels_panel (const panel_context &context, instance_id id);
GtkWidget *hotpixels_unavailable ();
void hotpixels_reading (GtkWidget *panel, std::optional<std::uint32_t> count);
}
