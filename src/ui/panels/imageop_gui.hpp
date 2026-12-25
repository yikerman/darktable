/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/edit_action.h"
#include "ui/bauhaus/controls.h"

namespace dt
{
// the slider owns its binding. unbind or destroy it before releasing the
// editor and actions.
void bind_exposure (GtkWidget *slider, edit_session &editor,
                    edit_actions &actions, edit_events &events,
                    instance_id target,
                    exposure_field field = exposure_field::ev);
void unbind_exposure (GtkWidget *slider);
}
