/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/libs/module_layouts.hpp"

namespace dt
{
void module_group_menu (GtkWidget *button, module_layouts &layouts,
                        module_tab tab, std::function<void ()> changed,
                        std::string_view operation_name = {});
}
