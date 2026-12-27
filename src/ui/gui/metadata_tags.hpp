/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/libs/utility.hpp"

namespace dt
{
struct action_call;
}

namespace dt::labels
{
extern const setting<bool> omit_hierarchy, ask_delete, pretty_location;
panel_instance metadata (desk &d);
panel_instance information (desk &d);
panel_instance tagging (desk &d);
void bind_row_move (GtkWidget *row, GtkWidget *container,
                    std::function<bool (GtkWidget *, double)> receive);
void tag_preferences (desk &d);
void tag (const action_call &call);
void repeat_tag (const action_call &call);
}
