/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/edit_presets.h"
#include "catalog/style_file.h"
#include "ui/gui/settings.hpp"

namespace dt
{
extern const setting<int> workflow_choice;

void sort_presets (std::span<menu_action> entries);
void edit_preset (GtkWidget *receiver, catalog_store &store,
                  const valid_edit &root, instance_id target,
                  const revision_resources &resources,
                  const std::string &name = {});
void manage_presets (GtkWidget *receiver, catalog_store &store,
                     const std::string &operation,
                     std::function<void (const std::string &)> edit,
                     std::function<void (const std::string &)> preview);
void import_recipe_dialog (GtkWidget *receiver, catalog_store &store,
                           std::string operation,
                           std::function<void ()> changed = {});
void export_recipe_dialog (GtkWidget *receiver, catalog_store &store,
                           recipe_name recipe);

GtkWidget *recipe_dialog (GtkWidget *receiver, const char *title,
                          GtkBox *content, const char *accept,
                          std::function<void ()> submit);
GtkEditable *recipe_entry (GtkBox *box, const char *label,
                           const std::string &text = {});
GtkCheckButton *recipe_check (GtkBox *box, const char *label, bool active);
class desk;
edit_style source_parts (desk &d, const browse_targets &targets);
void select_parts (GtkWidget *parent, const char *label, edit_style source,
                   bool safe, std::function<void (edit_style)> accept);
void edit_style_dialog (desk &d, GtkWidget *receiver, edit_style source,
                        const std::string &name = {},
                        std::function<void ()> saved = {});
void apply_parts (desk &d, const std::vector<version_info> &targets,
                  const edit_style &style, paste_mode mode,
                  bool duplicate = false);
}
