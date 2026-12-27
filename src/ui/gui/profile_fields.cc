/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gtk_ffi.hpp"
#include "ui/gui/preferences_dialogs.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt
{
unsigned
files::profile_fields::index (
    dt_colorspaces_color_profile_type_t profile) const
{
  auto it = std::ranges::find (types, profile);
  if (it == types.end ())
    throw std::invalid_argument (_ ("unsupported profile"));
  return it - types.begin ();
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
                                       bool allow_image, bool allow_xyz,
                                       const char *profile_label,
                                       const char *intent_label)
{
  std::vector<const char *> names;
  for (const auto &[profile, name] : profiles)
    if (output_choice (profile, allow_xyz)
        || (allow_image && profile == DT_COLORSPACE_NONE))
      {
        names.push_back (_ (name));
        types.push_back (profile);
      }
  type = choice (body, profile_label, names, index (initial.type));
  icc = path (body, _ ("ICC file"), file_choice::open, initial.filename);
  intent = choice (body, intent_label,
                   { _ ("perceptual"), _ ("relative colorimetric"),
                     _ ("saturation"), _ ("absolute colorimetric") },
                   initial.intent);
  bpc = toggle (body, _ ("black point compensation"), initial.bpc);
  peak = number (body, _ ("peak (nits)"), DT_HDR_REFERENCE_WHITE_NITS,
                 DT_HDR_PQ_PEAK_NITS,
                 initial.peak ? initial.peak : DT_HDR_DEFAULT_PEAK_NITS);
  changed (intent,
           [control = gtk::weak (GTK_WIDGET (bpc))] (unsigned i)
             {
               if (control)
                 gtk_widget_set_sensitive (
                     control.get (), i == DT_INTENT_RELATIVE_COLORIMETRIC);
             });
  const auto row = [] (auto *control)
    { return gtk::weak (gtk_widget_get_parent (GTK_WIDGET (control))); };
  changed (type,
           [types = types, path = row (icc), intent = row (intent),
            peak = row (peak), bpc = gtk::weak (GTK_WIDGET (bpc))] (unsigned i)
             {
               // a retained chooser can outlive the other fields
               if (!path || !intent || !peak || !bpc)
                 return;
               const auto t = types[i];
               const bool own = t != DT_COLORSPACE_NONE;
               gtk_widget_set_visible (path.get (), t == DT_COLORSPACE_FILE);
               gtk_widget_set_visible (intent.get (), own);
               gtk_widget_set_visible (bpc.get (), own);
               gtk_widget_set_visible (
                   peak.get (),
                   t == DT_COLORSPACE_FILE || linear_working (t)
                       || dt_colorspaces_hdr_transfer (t) == DT_HDR_PQ);
             });
}

std::optional<bound_target>
files::profile_fields::target () const
{
  const auto profile = types[read (type)];
  if (profile == DT_COLORSPACE_NONE)
    return {};
  return bind_profile ({ profile, "", dt_iop_color_intent_t (read (intent)),
                         read (bpc), float (read (peak)) },
                       read (icc));
}

dt_color_target_t
files::profile_fields::settings () const
{
  dt_color_target_t values{ types[read (type)], "",
                            dt_iop_color_intent_t (read (intent)), read (bpc),
                            float (read (peak)) };
  g_strlcpy (values.filename, read (icc).c_str (), sizeof values.filename);
  return values;
}

void
files::profile_fields::set (const dt_color_target_t &values) const
{
  gtk_drop_down_set_selected (type, index (values.type));
  gtk_editable_set_text (GTK_EDITABLE (icc), values.filename);
  gtk_drop_down_set_selected (intent, values.intent);
  gtk_check_button_set_active (bpc, values.bpc);
  gtk_spin_button_set_value (peak, values.peak);
}
}
