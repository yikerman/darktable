/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/libs/modulegroups.hpp"

namespace dt
{
std::optional<edit_projection> project_control (const canvas_frame &frame,
                                                const edit_session &editor,
                                                instance_id id);
std::optional<edit_projection> project_control (const canvas_frame &frame,
                                                const panel_context &context,
                                                instance_id id);
bool same_control_input (const canvas_frame &frame, const edit_session &editor,
                         instance_id id);
void append_operation_panels (std::vector<panel_definition> &panels);
panel_content field_panel (const panel_context &context, instance_id id,
                           bool quick = false);

void set_filename_labels (GtkDropDown *files);

// these helpers operate on a bound field_panel
GtkWidget *field_control (const panel_content &panel, const char *key);
GdkRGBA tint_color (float hue, float saturation = 1);
enum class tint_transfer
{
  direct,
  srgb
};
void add_tint_picker (const panel_content &panel, const char *hue,
                      const char *saturation, const char *label,
                      const char *section = nullptr,
                      tint_transfer transfer = tint_transfer::direct);
}
