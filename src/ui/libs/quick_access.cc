/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/accelerators.hpp"

namespace dt
{
GtkWidget *
quick_access (std::span<const exposure_target> targets, edit_session &editor,
              edit_actions &actions, edit_events &events)
{
  auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_add_css_class (box, "quick-access");
  for (const auto target : targets)
    gtk_box_append (GTK_BOX (box),
                    exposure_control (target, editor, actions, events));
  return box;
}
}
