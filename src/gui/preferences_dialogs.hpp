/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "gui/desktop/dialogs.h"
#include "gui/import_metadata.hpp"

namespace dt::files
{
// the window owns the controls. unmapping a chooser receiver revokes its pending reply.
struct form
{
  GtkWindow *window;
  GtkBox *body, *buttons;
  GtkLabel *feedback;

  form(GtkWindow *parent, const char *title);
  void accept(const char *label, std::function<void()> submit) const;
  void error(const char *text) const;
};

GtkWidget *button(GtkBox *row, const char *label, std::function<void()> run);
GtkBox *section(GtkBox *body, const char *label);
GtkDropDown *choice(GtkBox *body, const char *label, const std::vector<const char *> &names, unsigned index);
void changed(GtkDropDown *widget, std::function<void(unsigned)> run);
GtkCheckButton *toggle(GtkBox *body, const char *label, bool active);
GtkSpinButton *number(GtkBox *body, const char *label, int minimum, int maximum, int initial);
GtkEntry *text(GtkBox *body, const char *label, const std::string &initial);
GtkEntry *path(GtkBox *body, const char *label, file_choice type, const std::filesystem::path &initial);

inline std::string read(GtkEntry *widget) { return gtk_editable_get_text(GTK_EDITABLE(widget)); }
inline bool read(GtkCheckButton *widget) { return gtk_check_button_get_active(widget); }
inline int read(GtkSpinButton *widget) { return gtk_spin_button_get_value_as_int(widget); }
inline unsigned read(GtkDropDown *widget) { return gtk_drop_down_get_selected(widget); }

struct profile_fields
{
  GtkDropDown *type, *intent;
  GtkSpinButton *peak;
  GtkEntry *icc;
  GtkCheckButton *bpc;

  profile_fields(GtkBox *body, const dt_color_target_t &initial, bool allow_image);
  std::optional<bound_target> target() const;
  // unbound choices, to save and restore. the file can be missing.
  dt_color_target_t settings() const;
  void set(const dt_color_target_t &values) const;
};

struct metadata_inputs
{
  std::map<std::string, GtkEntry *> entries;
  explicit metadata_inputs(GtkBox *body, const metadata_fields &defaults);
  metadata_fields get() const;
};

struct metadata_selection
{
  std::map<std::string, GtkCheckButton *> fields;
  explicit metadata_selection(GtkBox *body, const std::set<std::string> &defaults);
  std::set<std::string> get() const;
};
}
