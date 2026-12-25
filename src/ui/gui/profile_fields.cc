/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/preferences_dialogs.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt
{
using files::profiles, files::profile_choice;

namespace
{
unsigned
_index (dt_colorspaces_color_profile_type_t type)
{
  auto it = std::ranges::find (profiles, type, &profile_choice::type);
  if (it == std::end (profiles))
    throw std::invalid_argument (_ ("unsupported profile"));
  return it - profiles;
}

std::vector<const char *>
_names (bool external, bool image)
{
  std::vector<const char *> names;
  for (auto [type, name] : profiles)
    if ((external || type != DT_COLORSPACE_FILE)
        && (image || type != DT_COLORSPACE_NONE))
      names.push_back (_ (name));
  return names;
}
}

bound_target
files::bind_profile (dt_color_target_t settings, const std::string &path)
{
  if (settings.type != DT_COLORSPACE_FILE)
    return bind_target (settings);
  const auto profile = pinned_asset::read (path);
  if (!profile)
    throw std::invalid_argument (_ ("cannot read ICC profile"));
  if (path.size () >= sizeof settings.filename)
    throw std::invalid_argument (_ ("ICC filename too long"));
  std::ranges::copy (path, settings.filename);
  settings.filename[path.size ()] = 0;
  return bind_target (settings, profile);
}

files::profile_fields::profile_fields (GtkBox *body,
                                       const dt_color_target_t &initial,
                                       bool allow_image)
{
  type = choice (body, _ ("profile"), _names (true, allow_image),
                 _index (initial.type));
  icc = path (body, _ ("ICC file"), file_choice::open, initial.filename);
  intent = choice (body, _ ("intent"),
                   { _ ("perceptual"), _ ("relative colorimetric"),
                     _ ("saturation"), _ ("absolute colorimetric") },
                   initial.intent);
  bpc = toggle (body, _ ("black point compensation"), initial.bpc);
  peak = number (body, _ ("peak (nits)"), DT_HDR_REFERENCE_WHITE_NITS,
                 DT_HDR_PQ_PEAK_NITS,
                 initial.peak ? initial.peak : DT_HDR_DEFAULT_PEAK_NITS);
  changed (intent,
           [control = bpc] (unsigned i)
             {
               gtk_widget_set_sensitive (GTK_WIDGET (control),
                                         i == DT_INTENT_RELATIVE_COLORIMETRIC);
             });
  changed (type,
           [f = *this] (unsigned i)
             {
               const auto t = profiles[i].type;
               const bool own = t != DT_COLORSPACE_NONE;
               gtk_widget_set_visible (
                   gtk_widget_get_parent (GTK_WIDGET (f.icc)),
                   t == DT_COLORSPACE_FILE);
               gtk_widget_set_visible (
                   gtk_widget_get_parent (GTK_WIDGET (f.intent)), own);
               gtk_widget_set_visible (GTK_WIDGET (f.bpc), own);
               gtk_widget_set_visible (
                   gtk_widget_get_parent (GTK_WIDGET (f.peak)),
                   t == DT_COLORSPACE_FILE || t == DT_COLORSPACE_LIN_REC709
                       || t == DT_COLORSPACE_LIN_REC2020
                       || t == DT_COLORSPACE_PROPHOTO_RGB
                       || dt_colorspaces_hdr_transfer (t) == DT_HDR_PQ);
             });
}

std::optional<bound_target>
files::profile_fields::target () const
{
  const auto profile = profiles[read (type)].type;
  if (profile == DT_COLORSPACE_NONE)
    return {};
  return bind_profile ({ profile, "", dt_iop_color_intent_t (read (intent)),
                         read (bpc), float (read (peak)) },
                       read (icc));
}

dt_color_target_t
files::profile_fields::settings () const
{
  dt_color_target_t values{ profiles[read (type)].type, "",
                            dt_iop_color_intent_t (read (intent)), read (bpc),
                            float (read (peak)) };
  g_strlcpy (values.filename, read (icc).c_str (), sizeof values.filename);
  return values;
}

void
files::profile_fields::set (const dt_color_target_t &values) const
{
  gtk_drop_down_set_selected (type, _index (values.type));
  gtk_editable_set_text (GTK_EDITABLE (icc), values.filename);
  gtk_drop_down_set_selected (intent, values.intent);
  gtk_check_button_set_active (bpc, values.bpc);
  gtk_spin_button_set_value (peak, values.peak);
}
}
