/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/bloom/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "ui/panels/operation_gui.hpp"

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
  auto *track = GTK_IS_DROP_DOWN (slider) ? slider : bauhaus::track (slider);
  graphene_rect_t bounds;
  if (!gtk_widget_compute_bounds (
          track, GTK_WIDGET (gtk_widget_get_root (track)), &bounds))
    g_error ("missing slider bounds");
  const int scale = gtk_widget_get_scale_factor (track);
  const int x = (bounds.origin.x + bounds.size.width * percent / 100) * scale;
  const int y = (bounds.origin.y + bounds.size.height / 2) * scale;
  return "search --onlyvisible --name ^dt-parity$ mousemove --window %1 "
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
  g_log_set_writer_func (dt::cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const instance_id id{ 1 };
  edit image;
  image.stack = { { id, exposure_settings{ 1.25f } } };
  edit_session editor (cases::valid (image));
  edit_events events;
  edit_actions actions (editor, events);
  auto *field
      = exposure_control ({ id, exposure_field::ev }, editor, actions, events);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_decorated (window, false);
  gtk_window_set_title (window, "dt-parity");
  gtk_window_set_default_size (window, 390, 480);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  gtk_window_set_child (window, GTK_WIDGET (box));
  gtk_box_append (box, field);
  edit other;
  const instance_id bloom{ 2 };
  other.stack = { { bloom, ops::bloom_settings{ 47 } } };
  edit_session generic (cases::valid (other));
  edit_actions generic_actions (generic, events);
  auto panel = field_panel ({ generic, generic_actions, events, {} }, bloom);
  auto subscription = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto *change = std::get_if<live_edit> (&event);
              change && change->session == generic.id ())
            panel.refresh (change->root->stack.front ());
        });
  gtk_box_append (box, panel.widget);
  int choice = 8;
  auto *mode = bauhaus::chooser (
      "Belichtungskorrektur",
      { { 8, "manuell" }, { 11, "automatisch" }, { 14, "fest" } }, 8,
      [&] (int v) { choice = v; }, 14);
  gtk_box_append (box, mode);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (field);
  _send ("search --onlyvisible --name ^dt-parity$ windowfocus --sync");
  _wait ([&] { return gtk_window_is_active (window); });
  auto click = _move (field, 75);
  auto undo_once = [&]
    {
      if (actions.send (editor.id (), undo{}) != action_result::changed
          || *editor.current () != image
          || actions.send (editor.id (), undo{}) != action_result::rejected)
        g_error ("expected one undo");
    };
  _send (click + " click --repeat 2 --delay 80 1");
  _wait ([&] { return !editor.dragging () && _shown (field) == 0; });
  undo_once ();
  auto *track = bauhaus::track (field);
  for (int i : { 0, 1 })
    {
      _send (_move (field, i ? 25 : 55) + " click 1");
      _wait ([&] { return _shown (field) != 1.25f; });
      if (i)
        gtk_widget_set_visible (field, false);
      else
        gtk_widget_grab_focus (mode);
      if (editor.dragging ()
          || editor.accepted ()
                     ->stack.front ()
                     .params.as<exposure_settings> ()
                     .ev
                 == 1.25f)
        return 5;
      undo_once ();
      gtk_widget_set_visible (field, true);
      gtk_test_widget_wait_for_draw (track);
    }
  gtk_test_accessible_assert_property (
      track, GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, "+1.250 EV");
  gtk_test_accessible_assert_property (mode, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "Belichtungskorrektur");
  auto *spin = GTK_WIDGET (bauhaus::entry (field));
  auto open = [&]
    {
      gtk_test_widget_wait_for_draw (track);
      _send (click + " click 3");
      _wait ([&]
               { return gtk_widget_get_mapped (spin) && editor.dragging (); });
    };
  open ();
  _send ("key 0 period 5 Escape");
  _wait ([&] { return !editor.dragging () && gtk_widget_has_focus (track); });
  if (*editor.current () != image
      || actions.send (editor.id (), undo{}) != action_result::rejected)
    return 1;
  open ();
  _send ("key Right Right");
  _wait (
      [&]
        {
          return editor.current ()->stack[0].params.as<exposure_settings> ().ev
                 == 1.35f;
        });
  _send ("key Escape");
  _wait ([&] { return !editor.dragging (); });
  if (*editor.current () != image
      || actions.send (editor.id (), undo{}) != action_result::rejected)
    return 2;
  open ();
  _send ("key 9 0 Return");
  _wait ([&] { return !editor.dragging () && _shown (field) == 18; });
  undo_once ();
  open ();
  _send ("key 2 slash 0 Return");
  _wait ([&] { return !editor.dragging (); });
  if (*editor.current () != image
      || actions.send (editor.id (), undo{}) != action_result::rejected)
    return 9;
  open ();
  _send ("key x plus 1 Return");
  _wait ([&] { return !editor.dragging () && _shown (field) == 2.25f; });
  undo_once ();
  for (const auto &[keys, expected] :
       std::initializer_list<std::pair<const char *, float>>{
           { "click 4", 1.3f },
           { "keydown Control_L click 4 keyup Control_L", 1.255f },
           { "keydown Shift_L click 4 keyup Shift_L", 1.75f },
           { "key ctrl+Right", 1.255f },
           { "key shift+Left", .75f } })
    {
      _send (click + " " + keys);
      _wait ([&] { return _shown (field) == expected; });
      undo_once ();
    }
  auto wait_clicks = [&]
    {
      int timeout;
      g_object_get (gtk_widget_get_settings (track), "gtk-double-click-time",
                    &timeout, nullptr);
      const auto until = g_get_monotonic_time () + (timeout + 50) * 1000;
      _wait ([&] { return g_get_monotonic_time () >= until; });
    };
  for (bool match : { true, false })
    {
      wait_clicks ();
      int attempted = 0;
      bauhaus::set_preset (
          field,
          [&]
            {
              ++attempted;
              return match
                     && actions.send (
                            editor.id (),
                            set_exposure{ id, exposure_field::ev, 2.5f })
                            == action_result::changed;
            });
      _send (_move (field, match ? 20 : 80)
             + " keydown Control_L click --repeat 2 --delay 80 1 keyup "
               "Control_L");
      _wait (
          [&]
            {
              return attempted == 1 && _shown (field) == (match ? 2.5f : 0.f);
            });
      undo_once ();
    }
  bauhaus::set_preset (field, {});
  _send (_move (panel.primary, 80) + " click --repeat 2 --delay 80 1");
  _wait ([&] { return !generic.dragging () && _shown (panel.primary) == 20; });
  if (generic_actions.send (generic.id (), undo{}) != action_result::changed
      || *generic.current () != other
      || generic_actions.send (generic.id (), undo{})
             != action_result::rejected)
    return 3;
  _send (_move (mode, 50) + " click 5");
  _wait ([&] { return choice == 11; });
  _send ("key Up");
  _wait ([&] { return choice == 8; });
  _send ("key Down");
  _wait ([&] { return choice == 11; });

  auto menu_open = [&]
    {
      auto *focus = gtk_root_get_focus (GTK_ROOT (window));
      return focus && gtk_widget_get_ancestor (focus, GTK_TYPE_POPOVER);
    };
  _send (_move (mode, 50) + " mousedown 1");
  _wait (menu_open);
  _send ("mouseup 1 click 1");
  _wait ([&] { return choice == 14 && !menu_open (); });
  _send ("key Up Up");
  _wait ([&] { return choice == 8; });
  for (const auto *command : { "click 3", "mousedown 1" })
    {
      wait_clicks ();
      _send (_move (mode, 50) + " " + command);
      _wait (menu_open);
      _send ("mouseup 1");
      _wait (menu_open);
      _send ("key Down Escape");
      _wait ([&] { return !menu_open (); });
      if (choice != 11)
        return 8;
      _send ("key Up");
      _wait ([&] { return choice == 8; });
    }
  wait_clicks ();
  _send (_move (mode, 50) + " mousedown 1");
  _wait (menu_open);
  _send ("mouseup 1 mousemove_relative -- 0 "
         + std::to_string (gtk_widget_get_height (mode)
                           * gtk_widget_get_scale_factor (mode))
         + " click 1");
  _wait ([&] { return choice == 11 && !menu_open (); });
  wait_clicks ();
  if (menu_open ())
    return 10;
  _send (_move (mode, 50) + " click 3");
  _wait (menu_open);
  _send ("key Up Return");
  _wait ([&] { return choice == 8 && !menu_open (); });
  gtk_drop_down_set_enable_search (GTK_DROP_DOWN (mode), true);
  _send (_move (mode, 50) + " click 3");
  _wait (menu_open);
  _send ("key a u t o Down Escape Escape");
  _wait ([&] { return !menu_open (); });
  if (choice != 11)
    return 11;
  bauhaus::set_custom_choice (mode, { 90, "eigene" });
  bauhaus::append_choice (mode, { 17, "weitere" });
  const auto custom = bauhaus::offered (mode).value ();
  if (choice != 11 || custom.ids.size () != 5 || custom.selected != 4
      || custom.ids[custom.selected] != 90 || custom.ids[3] != 17)
    return 12;
  _send ("key Up");
  _wait ([&] { return choice == 17; });
  bauhaus::set_choice (mode, 17);
  if (bauhaus::offered (mode)->ids.size () != 4)
    return 13;
  bauhaus::reset (mode);
  _wait ([&] { return choice == 14; });
  bauhaus::open_chooser (mode);
  _wait (menu_open);
  _send ("key End Return");
  _wait ([&] { return choice == 17 && !menu_open (); });
  auto *model = gtk_drop_down_get_model (GTK_DROP_DOWN (mode));
  bauhaus::set_custom_choice (mode, { 90, "eigene" });
  bauhaus::set_choices (mode, { { 4, "vier" }, { 9, "neun" } }, 9, 4);
  const auto updated = bauhaus::offered (mode).value ();
  if (choice != 17 || updated.ids.size () != 2 || updated.selected != 1
      || updated.reset != 0
      || gtk_drop_down_get_model (GTK_DROP_DOWN (mode)) != model)
    return 14;
  bauhaus::reset (mode);
  _wait ([&] { return choice == 4; });
  bauhaus::open_chooser (mode);
  _wait (menu_open);
  _send ("key End Return");
  _wait ([&] { return choice == 9 && !menu_open (); });
  open ();
  _send ("key Down");
  _wait ([&] { return *editor.current () != image; });
  unbind_exposure (field);
  if (editor.dragging () || *editor.current () != image
      || gtk_widget_get_visible (
          gtk_widget_get_ancestor (spin, GTK_TYPE_POPOVER)))
    return 4;
  gtk_test_widget_wait_for_draw (panel.primary);
  _send (_move (panel.primary, 25) + " click 1");
  _wait ([&] { return *generic.current () != other; });
  subscription.reset ();
  panel.unbind ();
  if (generic.dragging () || *generic.accepted () == other
      || generic_actions.send (generic.id (), undo{}) != action_result::changed
      || *generic.current () != other)
    return 6;
  int late = 0;
  bauhaus::set_change (panel.primary, [&] (drag_phase, double) { ++late; });
  wait_clicks ();
  if (late)
    return 7;
  gtk_window_destroy (window);
}
