/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/panels/imageop_gui.hpp"
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace dt
{
const field_spec &slider_spec (std::string_view name, std::string_view key);
double display_value (const field_spec &field, double authored);
bauhaus::limits field_limits (const field_spec &field);

std::optional<exposure_field> exposure_key (std::string_view key);

struct field_address
{
  instance_id id;
  std::string key;
};

// a control can set several fields in the same edit
using control_change = std::function<settings (const settings &, double)>;

enum class shortcut_effect;
struct tab_address
{
  std::function<std::string (shortcut_effect, double)> activate;
  bool linked;
};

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

struct operation_shortcut
{
  guint key;
  GdkModifierType modifiers;
  instance_id instance;
  std::string operation, field;
  int steps;
};

GtkWidget *exposure_control (exposure_target target, edit_session &editor,
                             edit_actions &actions, edit_events &events,
                             std::optional<exposure_settings> defaults = {});
GtkWidget *quick_access (std::span<const exposure_target> targets,
                         edit_session &editor, edit_actions &actions,
                         edit_events &events);
bool activate_shortcut (std::span<const exposure_shortcut> shortcuts,
                        guint key, GdkModifierType modifiers,
                        edit_session &editor, edit_actions &actions);
bool activate_shortcut (std::span<const operation_shortcut> shortcuts,
                        guint key, GdkModifierType modifiers,
                        edit_session &editor, edit_actions &actions);
}
