/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/vignette/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>

using namespace dt;
using namespace dt::ops;

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const instance_id id{ 8 };
  const auto send = [&] (edit_command command)
    { return actions.send (editor.id (), std::move (command)); };
  const auto defaults = operation_values (vignette_settings{});
  send (add_instance{ { id, defaults } });
  const panel_context context{ editor, actions, events, {} };
  const auto def
      = std::ranges::find (editor_panels (), std::string_view ("vignette"),
                           &panel_definition::name);
  if (def == editor_panels ().end ())
    return 1;
  auto panel = def->build (context, id);
  auto owned = gtk::hold (panel.widget);
  auto changes = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *change = std::get_if<live_edit> (&event))
            if (const auto *item = find_instance (*change->root, id))
              panel.refresh (*item);
        });
  const auto values = [&] { return *context.find<operation_values> (id); };
  auto *ratio = field_control (panel, "whratio");
  auto *check = GTK_CHECK_BUTTON (gtk_widget_get_prev_sibling (ratio));
  const auto field
      = [&] (const char *key) { return field_control (panel, key); };
  auto *heading = gtk_widget_get_next_sibling (field ("saturation"));
  if (!GTK_IS_LABEL (heading)
      || g_strcmp0 (gtk_label_get_text (GTK_LABEL (heading)),
                    "position / form"))
    return 13;
  auto *child = gtk_widget_get_first_child (panel.widget);
  for (auto *control :
       std::array{ field ("scale"), field ("falloff_scale"),
                   field ("brightness"), field ("saturation"), heading,
                   field ("center_x"), field ("center_y"), field ("shape"),
                   GTK_WIDGET (check), ratio, field ("dithering") })
    {
      if (child != control)
        return 14;
      child = gtk_widget_get_next_sibling (child);
    }
  if (child)
    return 15;
  auto *entry = bauhaus::entry (ratio);
  if (!gtk_widget_get_focusable (bauhaus::track (ratio))
      || !gtk_widget_is_sensitive (ratio))
    return 2;

  gtk_spin_button_set_value (entry, 1.625);
  const auto manual = values ();
  if (manual.get ("whratio") != 1.625f)
    return 3;
  gtk_check_button_set_active (check, true);
  const auto automatic = values ();
  if (!automatic.get<bool> ("autoratio") || automatic.get ("whratio") != 1.625f
      || gtk_widget_is_sensitive (ratio))
    return 4;
  gtk_check_button_set_active (check, false);
  if (values () != manual || gtk_spin_button_get_value (entry) != 1.625
      || !gtk_widget_is_sensitive (ratio))
    return 5;
  send (undo{});
  if (values () != automatic || !gtk_check_button_get_active (check)
      || gtk_widget_is_sensitive (ratio))
    return 6;
  send (redo{});
  if (values () != manual || gtk_check_button_get_active (check))
    return 7;

  const auto &spec = operation ("vignette");
  const auto lomo = preset (spec.name, spec.presets.at (0));
  for (const auto &p : { automatic, lomo, defaults, manual })
    {
      send (replace_settings{ id, p });
      if (!doc.save (store, events)
          || *document_session::open (store, version).editor.current ()
                 != *editor.current ())
        return 8;
      if (gtk_spin_button_get_value (entry) != p.get ("whratio")
          || bool (gtk_check_button_get_active (check))
                 != p.get<bool> ("autoratio")
          || bool (gtk_widget_is_sensitive (ratio))
                 == p.get<bool> ("autoratio"))
        return 9;
    }
  bauhaus::reset (ratio);
  if (values () != defaults)
    return 10;
  send (undo{});
  if (values () != manual)
    return 11;

  changes.reset ();
  panel.unbind ();
  gtk_check_button_set_active (check, true);
  gtk_spin_button_set_value (entry, .375);
  if (values () != manual)
    return 12;
}
