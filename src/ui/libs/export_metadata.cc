/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/preferences_dialogs.hpp"

#include <glib/gi18n.h>

namespace dt
{
files::metadata_selection::metadata_selection (
    GtkBox *body, const std::set<std::string> &defaults)
{
  for (auto key :
       { N_ ("artist"), N_ ("copyright"), N_ ("title"), N_ ("description") })
    fields.emplace (key, toggle (body, _ (key), defaults.contains (key)));
}

std::set<std::string>
files::metadata_selection::get () const
{
  std::set<std::string> selected;
  for (const auto &[key, widget] : fields)
    if (read (widget))
      selected.insert (key);
  return selected;
}
}
