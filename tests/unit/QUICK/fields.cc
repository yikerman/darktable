/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "tests/unit/support/edits.h"
#include "ui/gui/accelerators.hpp"
#include <cmath>

using namespace dt;

int
main ()
{
  gtk_init ();
  const std::array targets{
    exposure_target{ instance_id{ 9 }, exposure_field::ev },
    exposure_target{ instance_id{ 3 }, exposure_field::ev }
  };
  edit original{};
  for (auto target : targets)
    original.stack.push_back ({ target.instance, exposure_settings{} });
  edit_session editor (cases::valid (original));
  edit_events events;
  edit_actions actions (editor, events);
  auto *quick = quick_access (targets, editor, actions, events);
  auto *panel = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  g_object_ref_sink (quick);
  g_object_ref_sink (panel);
  int changes = 0;
  auto listener = events.subscribe ([&] (const edit_event &) { ++changes; });
  auto *control = gtk_widget_get_first_child (quick);
  for (std::size_t i = 0; i < targets.size (); ++i)
    {
      auto *full = exposure_control (targets[i], editor, actions, events);
      gtk_box_append (GTK_BOX (panel), full);
      const std::array keys{ exposure_shortcut{ GDK_KEY_e, GDK_CONTROL_MASK,
                                                targets[i], 1 } };
      if (full == control || gtk_widget_get_parent (control) != quick)
        return 1;
      auto expected = original;
      cases::set (expected.stack[i].params, &exposure_settings::ev, .05f);
      for (auto *widget :
           { full, control, static_cast<GtkWidget *> (nullptr) })
        {
          changes = 0;
          if (widget)
            gtk_spin_button_spin (bauhaus::entry (widget),
                                  GTK_SPIN_STEP_FORWARD, .05);
          else if (!activate_shortcut (keys, GDK_KEY_e, GDK_CONTROL_MASK,
                                       editor, actions))
            return 2;
          if (*editor.current () != expected || changes != 1)
            return 3;
          for (auto *w : { full, control })
            if (std::abs (gtk_spin_button_get_value (bauhaus::entry (w))
                          - .05f)
                > 1e-6)
              return 4;
          if (actions.send (editor.id (), undo{}) != action_result::changed
              || *editor.current () != original
              || actions.send (editor.id (), undo{})
                     != action_result::rejected)
            return 5;
        }
      control = gtk_widget_get_next_sibling (control);
    }
  g_object_unref (panel);
  g_object_unref (quick);
}
