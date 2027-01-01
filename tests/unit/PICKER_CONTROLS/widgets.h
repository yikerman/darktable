/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "tests/unit/DESK/steps.h"

namespace dt::cases
{
inline GtkWidget *
picker_widget (GtkWidget *panel, std::string_view name,
               std::source_location at = std::source_location::current ())
{
  auto *control
      = find (panel,
              [name] (GtkWidget *w)
                {
                  const auto *text = gtk_widget_get_tooltip_text (w);
                  return text && std::string_view (text).starts_with (name);
                });
  check (control, at);
  return control;
}

inline GtkCheckButton *
sample_marks (GtkWidget *panel)
{
  return GTK_CHECK_BUTTON (picker_widget (panel, "display samples on image"));
}
}
