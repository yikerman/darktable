/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/borders/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/modulegroups.hpp"

using namespace dt;
using cases::check;

static void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  check (ready (), at);
}

static void
_send (const std::string &sequence)
{
  int status;
  const std::string command = "xdotool " + sequence;
  check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                    &status, nullptr)
         && status == 0);
}

static GtkWidget *
_next (GtkWidget *widget, int n)
{
  for (int i = 0; i < n; ++i)
    widget = gtk_widget_get_next_sibling (widget);
  return widget;
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const auto source = paths.output / "chart.tif";
  cases::write_chart (source);
  edit_events events;
  catalog_store store (paths.database);
  const auto version = import_source (store, events, source);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  constexpr instance_id id{ 1 };
  const auto current = [&]
    {
      return editor.current ()
          ->stack.at (0)
          .params.as<ops::borders_settings> ();
    };
  check (
      actions.send (editor.id (), add_instance{ { id, defaults ("borders") } })
      == action_result::changed);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-borders");
  gtk_window_set_default_size (window, 260, 600);
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  std::function<void (std::array<float, 3>)> sample;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {},
                        [&] (instance_id target, auto answer)
                          {
                            check (target == id);
                            sample = std::move (answer);
                          });
    gtk_window_present (window);
    check (panels.focus (id));
    auto *basis = panels.control (id);
    auto *size = _next (basis, 1);
    auto *aspect = _next (basis, 2);
    auto *ratio = _next (basis, 3);
    auto *orientation = _next (basis, 4);
    auto *horizontal = _next (basis, 5);
    auto *vertical = _next (basis, 7);
    auto *frame_size = _next (basis, 9);
    auto *border_row = _next (basis, 11);
    auto *border_color = GTK_COLOR_DIALOG_BUTTON (
        _next (gtk_widget_get_first_child (border_row), 1));
    auto *border_picker = gtk_widget_get_last_child (border_row);
    auto *frame_row = _next (border_row, 1);
    auto *frame_color = GTK_COLOR_DIALOG_BUTTON (
        _next (gtk_widget_get_first_child (frame_row), 1));
    auto *frame_picker = gtk_widget_get_last_child (frame_row);
    auto keep = gtk::hold (GTK_WIDGET (frame_color));
    gtk_test_widget_wait_for_draw (basis);
    _send ("search --onlyvisible --name ^dt-borders$ windowfocus --sync");
    _wait ([&] { return gtk_window_is_active (window); });
    const auto choose = [] (GtkWidget *control, guint position)
      { gtk_drop_down_set_selected (GTK_DROP_DOWN (control), position); };
    const auto type = [&] (GtkWidget *field, const std::string &keys)
      {
        check (gtk_widget_grab_focus (bauhaus::track (field)));
        _send ("key Return");
        _wait ([&] { return editor.dragging ().has_value (); });
        _send ("key " + keys);
        _wait ([&] { return !editor.dragging (); });
      };
    check (gtk_drop_down_get_selected (GTK_DROP_DOWN (basis)) == 0);
    check (gtk_drop_down_get_selected (GTK_DROP_DOWN (aspect)) == 19);
    check (gtk_spin_button_get_value (bauhaus::entry (size)) > 9.99);
    const auto constant = editor.current ();
    type (ratio, "7 colon 3 Escape");
    check (editor.current () == constant && current ().aspect == -1.f);
    type (_next (horizontal, 1), "0 period 3 3 Return");
    check (current ().horizontal_offset == 1.f / 3);
    type (_next (vertical, 1), "0 period 6 2 5 Return");
    check (current ().vertical_offset == 5.f / 8);
    type (_next (horizontal, 1), "0 period 4 2 Return");
    check (current ().horizontal_offset == .42f);
    check (actions.send (editor.id (), undo{}) == action_result::changed
           && current ().horizontal_offset == 1.f / 3);
    choose (horizontal, 0);
    choose (vertical, 0);
    choose (basis, 3);
    choose (orientation, 1);
    choose (horizontal, 1);
    choose (vertical, 3);
    check (current ().basis == ops::border_basis::shorter
           && current ().orientation == ops::border_orientation::portrait
           && current ().horizontal_offset == 1.f / 3
           && current ().vertical_offset == 5.f / 8);
    choose (aspect, 5);
    check (current ().aspect == 16.f / 9);
    const auto before = editor.current ();
    const auto revisions = editor.revisions ().size ();
    const auto white = *gtk_color_dialog_button_get_rgba (border_color);
    type (ratio, "7 colon 3 Escape");
    check (editor.current () == before
           && editor.revisions ().size () == revisions);
    type (ratio, "7 colon 3 Return");
    check (std::abs (current ().aspect - 2.33f) < .001f);
    check (editor.revisions ().size () == revisions + 1);
    check (gdk_rgba_equal (&white,
                           gtk_color_dialog_button_get_rgba (border_color)));
    check (actions.send (editor.id (), undo{}) == action_result::changed
           && editor.current () == before);

    type (size, "0 Return");
    check (!gtk_widget_get_sensitive (frame_size)
           && !gtk_widget_is_sensitive (frame_picker));
    check (actions.send (editor.id (), undo{}) == action_result::changed);
    check (gtk_widget_get_sensitive (frame_size)
           && gtk_widget_is_sensitive (frame_picker));
    type (frame_size, "2 0 Return");
    check (current ().frame_size == .2f);

    const auto swatches = editor.current ();
    g_signal_emit_by_name (border_picker, "clicked");
    auto superseded = sample;
    g_signal_emit_by_name (frame_picker, "clicked");
    superseded ({ 0.f, 1.f, 0.f });
    check (editor.current () == swatches);
    sample ({ .2f, .3f, .4f });
    check (current ().frame_color == std::array{ .2f, .3f, .4f }
           && gdk_rgba_equal (
               &white, gtk_color_dialog_button_get_rgba (border_color)));
    const GdkRGBA chosen{ .8f, .28f, .5f, 1.f };
    gtk_color_dialog_button_set_rgba (frame_color, &chosen);
    check (current ().frame_color == std::array{ .8f, .28f, .5f });

    g_signal_emit_by_name (frame_picker, "clicked");
    const auto stale = sample;
    check (panels.reset (id));
    stale ({ .2f, .3f, .4f });
    check (editor.current ()->stack.front ().params == defaults ("borders"));
    check (gtk_drop_down_get_selected (GTK_DROP_DOWN (aspect)) == 19);
    check (gtk_color_dialog_button_get_rgba (frame_color)->red == 0.f);
    const auto preset = [&] (guint option)
      {
        auto *menu = panels.menu (id);
        check (menu
               && gtk_widget_activate_action (GTK_WIDGET (menu),
                                              "prompt.activate", "u", option));
      };
    preset (2);
    check (current ().color == std::array{ 0.f, 0.f, 0.f }
           && current ().aspect == 1.5f
           && gtk_color_dialog_button_get_rgba (border_color)->red == 0.f);
    preset (1);
    check (current ().color == std::array{ 1.f, 1.f, 1.f }
           && current ().aspect == 1.5f);
    check (actions.send (editor.id (), undo{}) == action_result::changed);
    check (current ().color == std::array{ 0.f, 0.f, 0.f });
    check (image->document.save (store, events));
    check (*document_session::open (store, version).editor.current ()
           == *editor.current ());

    g_signal_emit_by_name (frame_picker, "clicked");
    check (actions.send (editor.id (), delete_instance{ id })
           == action_result::changed);
    const auto after_delete = editor.current ();
    sample ({ .3f, .4f, .5f });
    gtk_color_dialog_button_set_rgba (frame_color, &chosen);
    check (editor.current () == after_delete);
  }
  gtk_window_destroy (window);
}
