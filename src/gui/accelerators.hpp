/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/imageop_gui.hpp"
#include <span>

namespace dt
{
struct exposure_target
{
  instance_id instance;
  exposure_field field;
};

struct exposure_shortcut
{
  guint key;
  GdkModifierType modifiers;
  exposure_target target;
  int steps;
};

GtkWidget *exposure_control(exposure_target target, edit_session &editor, edit_actions &actions,
                            edit_events &events, std::optional<exposure> defaults = {});
GtkWidget *quick_access(std::span<const exposure_target> targets, edit_session &editor,
                        edit_actions &actions, edit_events &events);
bool activate_shortcut(std::span<const exposure_shortcut> shortcuts, guint key, GdkModifierType modifiers,
                       edit_session &editor, edit_actions &actions);
}
