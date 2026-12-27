/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/panels/operation_gui.hpp"
#include <glib/gi18n.h>

namespace dt::ops
{
panel_content
defringe_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto *warning
      = gtk_label_new (_ ("this module is deprecated. please use the "
                          "chromatic aberration module instead."));
  gtk_label_set_wrap (GTK_LABEL (warning), true);
  gtk_label_set_max_width_chars (GTK_LABEL (warning), 0);
  gtk_label_set_xalign (GTK_LABEL (warning), 0);
  gtk_widget_add_css_class (warning, "dt_warning");
  gtk_box_prepend (GTK_BOX (panel.widget), warning);
  return panel;
}
}
