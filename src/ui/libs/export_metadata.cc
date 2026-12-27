/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/preferences_dialogs.hpp"
#include <glib/gi18n.h>
#include <sstream>

namespace dt::files
{
std::function<void (export_settings &)>
metadata_selection (GtkBox *body, const export_settings &initial)
{
  const auto support = supported_metadata (initial.output.format);
  const auto check = [&] (const char *label, bool active)
    { return toggle (body, label, active); };
  auto *rating = check (_ ("rating"), initial.rating);
  auto *tags = check (_ ("tags"), initial.tags);
  auto *hierarchy = check (_ ("hierarchical tags"), initial.hierarchy);
  auto *omit = choice (
      body, _ ("omit hierarchy"),
      { _ ("use preference"), _ ("no"), _ ("yes") },
      initial.omit_hierarchy ? 1 + unsigned (*initial.omit_hierarchy) : 0);
  auto *synonyms = check (_ ("synonyms"), initial.synonyms);
  auto *private_tags = check (_ ("private tags"), initial.include_private);
  auto *gps = check (_ ("geotags"), initial.gps);
  auto *exif = support.exif ? check (_ ("EXIF"), initial.exif) : nullptr;
  auto *iptc = support.iptc ? check (_ ("IPTC"), initial.iptc) : nullptr;
  std::map<std::string, GtkCheckButton *> fields;
  auto keys = initial.metadata;
  for (auto key :
       { N_ ("artist"), N_ ("copyright"), N_ ("title"), N_ ("description"),
         N_ ("creator"), N_ ("rights"), N_ ("publisher") })
    keys.emplace (key);
  for (const auto &key : keys)
    fields.emplace (key,
                    check (_ (key.c_str ()), initial.metadata.contains (key)));
  auto *caption
      = gtk_label_new (_ ("custom metadata, one key=expression per line"));
  gtk_label_set_wrap (GTK_LABEL (caption), true);
  gtk_box_append (body, caption);
  auto *editor = GTK_TEXT_VIEW (gtk_text_view_new ());
  gtk_text_view_set_wrap_mode (editor, GTK_WRAP_CHAR);
  gtk_widget_set_size_request (GTK_WIDGET (editor), -1, 62);
  auto *buffer = gtk_text_view_get_buffer (editor);
  std::string lines;
  for (const auto &[name, expr] : initial.formulas)
    lines += name + "=" + expr + "\n";
  gtk_text_buffer_set_text (buffer, lines.c_str (), -1);
  gtk_box_append (body, GTK_WIDGET (editor));
  return [=] (export_settings &s)
    {
      s.exif = exif && read (exif);
      s.iptc = iptc && read (iptc);
      s.rating = read (rating);
      s.tags = read (tags);
      s.hierarchy = read (hierarchy);
      s.synonyms = read (synonyms);
      s.include_private = read (private_tags);
      s.gps = read (gps);
      if (read (omit))
        s.omit_hierarchy = read (omit) == 2;
      for (const auto &[key, control] : fields)
        if (read (control))
          s.metadata.insert (key);
      GtkTextIter first, last;
      gtk_text_buffer_get_bounds (buffer, &first, &last);
      g_autofree char *raw
          = gtk_text_buffer_get_text (buffer, &first, &last, true);
      std::istringstream input (raw);
      for (std::string row; std::getline (input, row);)
        if (!row.empty ())
          {
            auto eq = row.find ('=');
            if (!eq || eq == row.npos)
              throw std::invalid_argument (
                  _ ("enter custom metadata as key=expression"));
            s.formulas.emplace (row.substr (0, eq), row.substr (eq + 1));
          }
    };
}
}
