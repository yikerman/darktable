/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/view_router.hpp"
#include <glib/gi18n.h>

namespace dt
{
inline const setting<bool> peaking{ "lighttable", "focus_peaking",
                                    N_ ("toggle focus peaking"), false };

inline const setting<bool> center_strip{
  "filmstrip/ui", "auto_scroll",
  N_ ("auto-scroll filmstrip to center on selected image"), true
};
inline const setting<bool> prefer_hover{
  .group = "plugins/lighttable",
  .key = "act_on",
  .label = N_ ("prioritize the hovered image over the selected images"),
  .initial = true,
  .first_run = welcome_page::hover
};

void bind_board (desk &d, thumb_table &table, bool strip);
void update_board (desk &d, thumb_table &table, bool strip);
std::vector<action_spec> color_labels ();
void leave_preview (desk &d);
void release_preview (desk &d);
}
