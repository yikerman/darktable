/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/import_metadata.hpp"

#include <glib/gi18n.h>

namespace dt::files
{
// the window owns the controls. unmapping a chooser receiver revokes its
// pending reply.
struct form
{
  GtkWindow *window;
  GtkBox *body, *buttons;
  GtkLabel *feedback;

  form (GtkWindow *parent, const char *title);
  void accept (const char *label, std::function<void ()> submit) const;
  void error (const char *text) const;
};

GtkWidget *button (GtkBox *row, const char *label, std::function<void ()> run);
void clicked (GtkWidget *button, std::function<void ()> run);
GtkBox *section (GtkBox *body, const char *label);
GtkDropDown *choice (GtkBox *body, const char *label,
                     const std::vector<const char *> &names, unsigned index);
void changed (GtkDropDown *widget, std::function<void (unsigned)> run);
GtkCheckButton *toggle (GtkBox *body, const char *label, bool active);
GtkSpinButton *number (GtkBox *body, const char *label, int minimum,
                       int maximum, int initial);
GtkEntry *text (GtkBox *body, const char *label, const std::string &initial);
GtkEntry *path (GtkBox *body, const char *label, file_choice type,
                const std::filesystem::path &initial);

inline std::string
read (GtkEntry *widget)
{
  return gtk_editable_get_text (GTK_EDITABLE (widget));
}
inline bool
read (GtkCheckButton *widget)
{
  return gtk_check_button_get_active (widget);
}
inline int
read (GtkSpinButton *widget)
{
  return gtk_spin_button_get_value_as_int (widget);
}
inline unsigned
read (GtkDropDown *widget)
{
  return gtk_drop_down_get_selected (widget);
}

struct profile_choice
{
  dt_colorspaces_color_profile_type_t type;
  const char *name;
};

inline constexpr profile_choice profiles[]{
  { DT_COLORSPACE_SRGB, N_ ("sRGB (web-safe)") },
  { DT_COLORSPACE_ADOBERGB, N_ ("Adobe RGB (compatible)") },
  { DT_COLORSPACE_LIN_REC709, N_ ("linear Rec709 RGB") },
  { DT_COLORSPACE_REC709, N_ ("Rec709 RGB") },
  { DT_COLORSPACE_LIN_REC2020, N_ ("linear Rec2020 RGB") },
  { DT_COLORSPACE_PQ_REC2020, N_ ("PQ Rec2020 RGB") },
  { DT_COLORSPACE_HLG_REC2020, N_ ("HLG Rec2020 RGB") },
  { DT_COLORSPACE_PQ_P3, N_ ("PQ P3 RGB") },
  { DT_COLORSPACE_HLG_P3, N_ ("HLG P3 RGB") },
  { DT_COLORSPACE_DISPLAY_P3, N_ ("Display P3 RGB") },
  { DT_COLORSPACE_SRGB_TRC_REC2020, N_ ("Rec2020 RGB (sRGB transfer)") },
  { DT_COLORSPACE_PROPHOTO_RGB, N_ ("linear ProPhoto RGB") },
  { DT_COLORSPACE_XYZ, N_ ("linear XYZ") },
  { DT_COLORSPACE_LAB, N_ ("Lab") },
  { DT_COLORSPACE_INFRARED, N_ ("linear infrared BGR") },
  { DT_COLORSPACE_BRG, N_ ("BRG (for testing)") },
  { DT_COLORSPACE_FILE, N_ ("ICC file") },
  { DT_COLORSPACE_NONE, N_ ("image output") }
};

inline bool
output_choice (dt_colorspaces_color_profile_type_t type, bool allow_xyz)
{
  return dt_color_output_supported (type)
         && (allow_xyz || type != DT_COLORSPACE_XYZ);
}

// read the ICC file, if the type names one
bound_target bind_profile (dt_color_target_t settings,
                           const std::string &path);

struct profile_fields
{
  GtkDropDown *type, *intent;
  GtkSpinButton *peak;
  GtkEntry *icc;
  GtkCheckButton *bpc;

  profile_fields (GtkBox *body, const dt_color_target_t &initial,
                  bool allow_image, bool allow_xyz = false,
                  const char *profile_label = _ ("profile"),
                  const char *intent_label = _ ("intent"));
  std::optional<bound_target> target () const;
  // unbound choices, to save and restore. the file can be missing.
  dt_color_target_t settings () const;
  void set (const dt_color_target_t &values) const;

private:
  std::vector<dt_colorspaces_color_profile_type_t> types;
  unsigned index (dt_colorspaces_color_profile_type_t profile) const;
};

struct metadata_inputs
{
  std::map<std::string, GtkEntry *> entries;
  explicit metadata_inputs (GtkBox *body, const metadata_fields &defaults);
  metadata_fields get () const;
};

struct metadata_selection
{
  std::map<std::string, GtkCheckButton *> fields;
  explicit metadata_selection (GtkBox *body,
                               const std::set<std::string> &defaults);
  std::set<std::string> get () const;
};
}
