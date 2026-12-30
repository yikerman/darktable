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
extern const setting<int> workflow_choice, ashift_autocrop_choice;
extern const setting<bool> per_camera, zoom_step;
extern const setting<bool> builtins_first, hide_builtins, ask_delete_preset;

void preset_preferences (GtkBox *box, catalog_store &store,
                         const settings_store &settings);
void delete_preset (GtkWidget *receiver, catalog_store &store,
                    recipe_name recipe, bool ask,
                    std::function<void ()> changed = {});

void prepare_presets (std::span<menu_action> entries, bool builtin = false);
struct module_presets
{
  valid_edit root;
  instance_id id;
  settings initial;
  bool mosaic, hide, first;
};

struct preset_entry
{
  std::string name;
  std::variant<partial_settings, color_change> value;
  bool builtin = false;
  bool operator== (const preset_entry &) const = default;
};

struct preset_row
{
  menu_action menu;
  preset_entry entry;
};

struct preset_rows
{
  std::vector<preset_row> choices;
  bool personal = false;
  const preset_row *selected () const;
  void select (const preset_entry *prior);
};

preset_rows module_choices (catalog_store &store, const module_presets &input,
                            const revision_resources &resources, bool wheel);
preset_rows color_choices (catalog_store &store, std::string_view panel,
                           const edit &root);

class work_queue;
bool reading_presets (GtkWidget *receiver);
void clear_preset_focus (GtkWidget *receiver);
void remember_preset (GtkWidget *receiver, recipe_name choice);
recipe_name last_preset (GtkWidget *receiver, catalog_store &store);
void focus_preset (GtkWidget *receiver, catalog_store &store,
                   work_queue *workers,
                   std::function<recipe_name (catalog_store &)> match);
struct color_panel;
using preset_target = std::variant<instance_id, const color_panel *>;
std::string update_preset_label (const std::string &name);
void edit_preset (GtkWidget *receiver, catalog_store &store,
                  const valid_edit &root, preset_target target,
                  const revision_resources &resources,
                  const std::string &name = {}, bool ask = true,
                  std::function<void (const std::string &)> saved = {});
void update_preset (GtkWidget *receiver, catalog_store &store,
                    const valid_edit &root, preset_target target,
                    const revision_resources &resources,
                    const std::string &name, bool ask);
void manage_presets (GtkWidget *receiver, catalog_store &store,
                     const std::string &operation,
                     std::function<void (const std::string &)> edit,
                     std::function<void (const std::string &)> preview,
                     bool ask = true);
void import_recipe_dialog (GtkWidget *receiver, catalog_store &store,
                           std::optional<std::string> operation,
                           std::function<void ()> changed = {});
void export_recipes_dialog (GtkWidget *receiver, catalog_store &store,
                            std::vector<recipe_name> recipes);

GtkWidget *recipe_dialog (GtkWidget *receiver, const char *title,
                          GtkBox *content, const char *accept,
                          std::function<void ()> submit,
                          menu_action alternative = {});
GtkEditable *recipe_entry (GtkBox *box, const char *label,
                           const std::string &text = {});
std::function<std::vector<fact_condition> ()>
recipe_criteria (GtkBox *box, const std::vector<fact_condition> &conditions);
GtkCheckButton *recipe_check (GtkBox *box, const char *label, bool active);
class desk;
edit_style source_parts (desk &d, const browse_targets &targets);
void
select_parts (GtkWidget *parent, const edit_style &source,
              const part_selection &selection, bool paste,
              std::function<void (const part_selection &, paste_mode)> accept);
GtkWidget *edit_style_dialog (desk &d, GtkWidget *receiver, edit_style source,
                              const std::string &name = {},
                              std::function<void (const std::string &)> saved
                              = {});
void apply_parts (desk &d, const std::vector<version_info> &targets,
                  std::span<const edit_style> styles, paste_mode mode,
                  bool duplicate = false);
}
