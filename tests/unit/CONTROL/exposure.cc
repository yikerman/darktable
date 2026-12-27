/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "tests/unit/support/edits.h"
#include "ui/panels/imageop_gui.hpp"

#include <source_location>

using namespace dt;

static void
_send (const std::string &sequence)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + sequence).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", sequence.c_str ());
}

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 2 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("input timed out at %u", site.line ());
}

static std::string
_move (GtkWidget *slider, int percent)
{
  auto *track = bauhaus::track (slider);
  graphene_rect_t bounds;
  if (!gtk_widget_compute_bounds (
          track, GTK_WIDGET (gtk_widget_get_root (track)), &bounds))
    g_error ("missing slider bounds");
  const int scale = gtk_widget_get_scale_factor (track);
  const int x = (bounds.origin.x + bounds.size.width * percent / 100) * scale;
  const int y = (bounds.origin.y + bounds.size.height / 2) * scale;
  return "search --onlyvisible --name ^dt-control$ mousemove --window %1 "
         + std::to_string (x) + " " + std::to_string (y);
}

static float
_shown (GtkWidget *slider)
{
  return gtk_spin_button_get_value (bauhaus::entry (slider));
}

int
main ()
{
  gtk_init ();
  const instance_id a{ 9 }, b{ 2 };
  edit initial{};
  initial.stack = { { a, exposure_settings{ 1 }, false },
                    { b, exposure_settings{ -1 } } };
  edit_session session (cases::valid (initial)),
      reopened (cases::valid (initial));
  edit_events events;
  edit_actions actions (session, events), other (reopened, events);
  const auto id = session.id ();
  int changes = 0;
  auto count = events.subscribe (
      [&] (const edit_event &event)
        {
          if (std::holds_alternative<live_edit> (event))
            ++changes;
        });

  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_decorated (window, false);
  gtk_window_set_title (window, "dt-control");
  gtk_window_set_default_size (window, 390, 230);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  gtk_window_set_child (window, GTK_WIDGET (box));
  const bauhaus::limits ev{ -18, 18, .1, 0, 3 };
  auto *first = bauhaus::slider ("exposure", ev, 0, {});
  auto *second = bauhaus::slider ("exposure", ev, 0, {});
  auto *black = bauhaus::slider ("black", { -1, 1, .001, 0, 6 }, 0, {});
  for (auto *slider : { first, second, black })
    gtk_box_append (box, slider);
  bind_exposure (first, session, actions, events, a);
  bind_exposure (second, session, actions, events, b);
  bind_exposure (black, session, actions, events, a, exposure_field::black);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (first);
  _send ("search --onlyvisible --name ^dt-control$ windowfocus --sync");
  _wait ([&] { return gtk_window_is_active (window); });
  if (changes || _shown (first) != 1 || _shown (second) != -1)
    return 1;

  _send (_move (first, 54) + " mousedown 1");
  _wait ([&] { return session.dragging ().has_value (); });
  _send (_move (first, 65));
  _wait ([&] { return _shown (first) > 4; });
  if (*session.accepted () != initial || session.dragging ()->instance != a)
    return 2;
  _send (_move (first, 70) + " mouseup 1");
  _wait ([&] { return !session.dragging (); });
  const auto committed = session.accepted ();
  if (!committed->stack[0].enabled
      || committed->stack[0].params.as<exposure_settings> ().ev
             != _shown (first)
      || committed->stack[1] != initial.stack[1] || _shown (second) != -1)
    return 3;

  _send (_move (second, 70) + " mousedown 1");
  _wait ([&] { return session.dragging () && _shown (second) > 0; });
  _send ("key Escape mouseup 1");
  _wait ([&] { return !session.dragging (); });
  if (session.current () != committed || _shown (second) != -1)
    return 4;
  if (actions.send (id, undo{}) != action_result::changed
      || *session.current () != initial
      || actions.send (id, undo{}) != action_result::rejected
      || _shown (first) != 1)
    return 5;

  // the shared correction must update both fields without generating another
  // command
  const int before = changes;
  gtk_spin_button_set_value (bauhaus::entry (black), .99);
  if (changes != before + 1 || _shown (first) != 0
      || _shown (black) != float (.99))
    return 6;
  if (actions.send (id, undo{}) != action_result::changed
      || _shown (first) != 1 || _shown (black) != 0)
    return 7;

  _send (_move (first, 20) + " mousedown 1");
  _wait ([&] { return session.dragging () && _shown (first) < 0; });
  bind_exposure (first, reopened, other, events, a);
  if (session.dragging () || *session.current () != initial
      || _shown (first) != 1)
    return 8;
  _send (_move (first, 80) + " mouseup 1 key Right");
  _wait ([&] { return _shown (first) > 1; });
  if (_shown (first) != float (1.1) || *session.current () != initial
      || other.send (reopened.id (), undo{}) != action_result::changed
      || *reopened.current () != initial)
    return 9;

  actions.send (id, delete_instance{ a });
  if (gtk_widget_is_sensitive (black) || !gtk_widget_is_sensitive (first))
    return 10;
  actions.send (id, undo{});
  if (!gtk_widget_is_sensitive (black))
    return 11;
  unbind_exposure (first);
  other.send (reopened.id (), set_exposure{ a, exposure_field::ev, 3 });
  if (_shown (first) != 1)
    return 12;
  // an edit observer can close the window during a drag update
  bool closed = false;
  auto close = events.subscribe (
      [&] (const edit_event &)
        {
          if (!closed)
            {
              closed = true;
              gtk_window_destroy (window);
            }
        });
  _send (_move (second, 15) + " mousedown 1");
  _wait ([&] { return closed; });
  _send ("mouseup 1");
  if (session.dragging () || *session.current () != initial)
    return 13;
  actions.send (id, set_exposure{ b, exposure_field::ev, 2 });
}
