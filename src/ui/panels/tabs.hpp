/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/actions.hpp"
#include "ui/libs/modulegroups.hpp"

namespace dt
{
constexpr panel_element
tab_element (const char *key, const char *label)
{
  return { key, label, panel_element::kind::tab, {}, shortcut_effect::up };
}

// only the page's own controls participate. rows may wrap a control and
// sections inside the page have their own reset (gtk.c:6405-6440)
struct tab_fields
{
  struct field
  {
    std::string key;
    GtkWidget *widget;
    bool marker = true;
  };
  std::vector<field> controls{};
  std::function<void ()> extra{};

  void add (GtkWidget *widget);
};

using tab_adjust = void (*) (settings &, const settings &, std::string_view);

struct tab_layout
{
  std::span<const panel_element> elements;
  bool focusable = false;
  bool linked = false;
};

void bind_tabs (panel_content &panel, const panel_context &context,
                instance_id id, GtkNotebook *book, tab_layout layout,
                std::vector<tab_fields> fields = {},
                tab_adjust adjust = nullptr);
void bind_channels (panel_content &panel, const panel_context &context,
                    instance_id id, std::span<GtkToggleButton *const> buttons,
                    std::span<const panel_element> elements);
}
