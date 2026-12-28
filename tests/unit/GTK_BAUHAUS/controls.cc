/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/bauhaus/controls.h"
#include "tests/unit/support/gtk_x11.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <source_location>

using namespace dt;
using namespace dt::bauhaus;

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

static GtkGesture *
_stylus (GtkWidget *widget)
{
  GListModel *controllers = gtk_widget_observe_controllers (widget);
  GtkGesture *result = nullptr;
  for (guint i = 0; i < g_list_model_get_n_items (controllers); ++i)
    {
      auto *controller = g_list_model_get_item (controllers, i);
      if (GTK_IS_GESTURE_STYLUS (controller))
        result = GTK_GESTURE (controller);
      else
        g_object_unref (controller);
    }
  g_object_unref (controllers);
  return result;
}

static std::uint32_t
_pixel (GtkWidget *widget, int x)
{
  gtk_test_widget_wait_for_draw (widget);
  const auto width = gtk_widget_get_width (widget),
             height = gtk_widget_get_height (widget);
  auto *paintable = gtk_widget_paintable_new (widget);
  auto *snapshot = gtk_snapshot_new ();
  gdk_paintable_snapshot (paintable, GTK_SNAPSHOT (snapshot), width, height);
  auto *node = gtk_snapshot_free_to_node (snapshot);
  auto *surface
      = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, width, height);
  auto *cr = cairo_create (surface);
  gsk_render_node_draw (node, cr);
  cairo_surface_flush (surface);
  const auto row = cairo_image_surface_get_data (surface)
                   + height / 2 * cairo_image_surface_get_stride (surface);
  const auto pixel = reinterpret_cast<const std::uint32_t *> (row)[x];
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  gsk_render_node_unref (node);
  g_object_unref (paintable);
  return pixel;
}

static void
_chooser_keys (GtkWindow *window, GtkBox *box)
{
  int applied = -1;
  auto *choice = chooser ("profile",
                          { { 10, "zero" },
                            { 11, "blue one" },
                            { 12, "two" },
                            { 13, "blue three" },
                            { 14, "four" },
                            { 15, "blue five" },
                            { 16, "six" },
                            { 17, "seven" },
                            { 18, "eight" } },
                          17, [&] (int id) { applied = id; });
  gtk_box_append (box, choice);
  auto *popup = gtk_widget_get_last_child (choice);
  if (!GTK_IS_POPOVER (popup))
    g_error ("chooser popup is missing");
  const auto mapped = [&] { return gtk_widget_get_mapped (popup); };
  const auto open = [&]
    {
      gtk_popover_popup (GTK_POPOVER (popup));
      _wait (mapped);
    };
  const auto closed = [&]
    {
      _wait ([&] { return !mapped (); });
      auto *focus = gtk_window_get_focus (window);
      if (!focus || !gtk_widget_is_ancestor (focus, choice)
          || gtk_widget_is_ancestor (focus, popup))
        g_error ("chooser did not regain focus");
    };
  const auto expect = [&] (int id)
    {
      if (applied != id)
        g_error ("expected chooser option %d, got %d", id, applied);
    };

  gtk_test_widget_wait_for_draw (choice);
  gtk_widget_grab_focus (choice);
  open ();
  _send ("key Home Down Down Down Down Return");
  closed ();
  expect (14);

  open ();
  _send ("type BlUe");
  _send ("key Home Down");
  _wait ([&] { return applied == 13; });
  _send ("key End KP_Enter");
  closed ();
  expect (15);

  open ();
  _send ("type three");
  _send ("key Return");
  closed ();
  expect (13);

  open ();
  _send ("type blue");
  _send ("key Return x Return BackSpace");
  _wait (
      [&]
        {
          auto *focus = gtk_window_get_focus (window);
          return mapped () && GTK_IS_EDITABLE (focus)
                 && !g_strcmp0 ("blue",
                                gtk_editable_get_text (GTK_EDITABLE (focus)));
        });
  expect (13);
  _send ("key Home Escape");
  closed ();
  expect (11);

  gtk_box_remove (box, choice);
}

int
main ()
{
  gtk_init ();
  g_log_set_writer_func (dt::cases::popup_log, nullptr, nullptr);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_decorated (window, false);
  gtk_window_set_title (window, "dt-bauhaus");
  gtk_window_set_default_size (window, 420, 220);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 6));
  gtk_window_set_child (window, GTK_WIDGET (box));

  std::vector<drag_phase> phases;
  double value = 0;
  int commits = 0;
  auto *field = slider ("exposure", { -4, 4, .1, .5, 3 }, 0,
                        [&] (drag_phase phase, double next)
                          {
                            phases.push_back (phase);
                            value = next;
                            if (phase == drag_phase::end)
                              ++commits;
                          });
  gtk_box_append (box, field);
  std::vector<double> result;
  auto *band = range ("hue", { 0, 1, .1, 0, 2 }, { .2, .8 }, { .4, .5 },
                      [&] (drag_phase phase, const auto &values)
                        {
                          if (phase == drag_phase::end)
                            result = values;
                        },
                      { { 0, { 1, 0, 0, 1 } },
                        { .5, { 0, 1, 0, 1 } },
                        { 1, { 0, 0, 1, 1 } } });
  gtk_box_append (box, band);
  int mode = -1;
  auto *drop = chooser ("mode", { { 71, "automatisch" }, { 5, "manuell" } }, 5,
                        [&] (int id) { mode = id; });
  gtk_box_append (box, drop);
  gtk_window_present (window);
  gtk_widget_grab_focus (track (field));
  gtk_test_widget_wait_for_draw (track (field));
  _send ("search --onlyvisible --name ^dt-bauhaus$ windowfocus --sync");
  _wait ([&] { return gtk_window_is_active (window); });

  gtk_test_accessible_assert_role (GTK_ACCESSIBLE (track (field)),
                                   GTK_ACCESSIBLE_ROLE_SLIDER);
  gtk_test_accessible_assert_property (GTK_ACCESSIBLE (track (field)),
                                       GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "exposure");
  gtk_test_accessible_assert_property (GTK_ACCESSIBLE (track (field)),
                                       GTK_ACCESSIBLE_PROPERTY_VALUE_NOW, 0.);
  if (!phases.empty () || mode != -1)
    return 1;
  gtk_drop_down_set_selected (GTK_DROP_DOWN (drop), 0);
  if (mode != 71)
    return 2;
  set_choice (drop, 5);
  if (mode != 71 || gtk_drop_down_get_selected (GTK_DROP_DOWN (drop)) != 1)
    return 3;

  const int center = gtk_widget_get_width (track (band)) / 2;
  const auto sample = [&] { return _pixel (track (field), center + 4); };
  set_marker (window, marker::circle);
  const auto circle = sample ();
  set_marker (window, marker::bar);
  if (sample () == circle || commits)
    return 23;
  set_marker (window, marker::triangle);
  const auto first = _pixel (track (band), center);
  set_range (band, { .2, .8 });
  if (!result.empty () || first == _pixel (track (band), center))
    return 17;
  set_range (band, { .4, .5 });

  _send ("key Right");
  _wait ([&] { return commits == 1; });
  if (std::abs (value - .1) > 1e-9
      || phases
             != std::vector{ drag_phase::begin, drag_phase::update,
                             drag_phase::end })
    return 4;
  _send ("key Return ctrl+a 1 period 2 3 7 Return");
  _wait ([&] { return commits == 2; });
  if (std::abs (value - 1.237) > 1e-9)
    return 5;
  set_value (field, -.25);
  gtk_test_accessible_assert_property (
      GTK_ACCESSIBLE (track (field)), GTK_ACCESSIBLE_PROPERTY_VALUE_NOW, -.25);
  if (gtk_spin_button_get_value (entry (field)) != -.25 || commits != 2)
    return 6;
  _send ("key Return ctrl+a 3");
  _wait (
      [&]
        {
          return std::string (
                     gtk_editable_get_text (GTK_EDITABLE (entry (field))))
                 == "3";
        });
  _send ("key Escape");
  _wait ([&] { return gtk_widget_has_focus (track (field)); });
  if (commits != 2 || gtk_spin_button_get_value (entry (field)) != -.25)
    return 14;
  _send ("key BackSpace");
  _wait ([&] { return commits >= 3; });
  if (value != .5 || commits != 3)
    return 7;

  gtk_widget_grab_focus (track (band));
  _send ("key End");
  _wait ([&] { return !result.empty (); });
  if (result != std::vector{ .5, .5 })
    return 8;
  _send ("key Page_Up Right");
  _wait ([&] { return result[1] > .5; });
  if (result != std::vector{ .5, .6 })
    return 9;

  auto *pen = _stylus (track (field));
  const int width = gtk_widget_get_width (track (field));
  phases.clear ();
  g_signal_emit_by_name (pen, "down", 7., 9.);
  g_signal_emit_by_name (pen, "motion", width / 2., 9.);
  g_signal_emit_by_name (pen, "up", width - 7., 9.);
  if (value != 4 || commits != 4 || phases.front () != drag_phase::begin
      || phases.back () != drag_phase::end)
    return 10;
  g_signal_emit_by_name (pen, "down", 7., 9.);
  g_signal_emit_by_name (pen, "motion", width / 2., 9.);
  _send ("key Escape");
  _wait ([&] { return phases.back () == drag_phase::cancel; });
  if (value != 4 || commits != 4)
    return 11;
  g_signal_emit_by_name (pen, "down", 7., 9.);
  int late = 0;
  set_change (field, [&] (drag_phase, double) { ++late; });
  g_signal_emit_by_name (pen, "up", width / 2., 9.);
  if (late || commits != 4 || value != 4
      || phases.back () != drag_phase::cancel)
    return 12;

  int complete = 0;
  set_change (field,
              [active = false, &complete] (drag_phase phase, double) mutable
                {
                  if (phase == drag_phase::begin)
                    active = true;
                  if (phase == drag_phase::end && active)
                    ++complete;
                });
  _send ("key Left");
  _wait ([&] { return complete; });
  if (complete != 1)
    return 15;

  // an edit observer can close the panel during its final update
  GtkWidget *temporary = slider ("preview", { 0, 1, .1, .5, 2 }, 0, {});
  gtk_box_append (box, temporary);
  gtk_test_widget_wait_for_draw (track (temporary));
  bool removed = false, canceled = false;
  set_change (temporary,
              [&] (drag_phase phase, double)
                {
                  if (phase == drag_phase::update)
                    {
                      gtk_box_remove (box, temporary);
                      removed = true;
                    }
                  else if (phase == drag_phase::cancel)
                    canceled = true;
                  else if (phase == drag_phase::end)
                    g_error ("gesture outlived the control");
                });
  auto *tool = _stylus (track (temporary));
  g_signal_emit_by_name (tool, "down", 7., 8.);
  g_signal_emit_by_name (tool, "up", 60., 8.);
  g_object_unref (tool);
  if (!removed || !canceled)
    return 16;

  auto *soft = slider ("radius", { 0, 50, .1, 15, 2, 1, 30 }, 15, {});
  gtk_box_append (box, soft);
  auto *surface = track (soft);
  gtk_test_widget_wait_for_draw (surface);
  auto *stylus = _stylus (surface);
  const double right = gtk_widget_get_width (surface) - 7.;
  auto *spin = entry (soft);
  gtk_spin_button_set_value (spin, 45);
  g_signal_emit_by_name (stylus, "down", 7., 9.);
  if (gtk_spin_button_get_value (spin) != 1)
    return 18;
  g_signal_emit_by_name (stylus, "motion", (7. + right) / 2, 9.);
  if (gtk_spin_button_get_value (spin) != 23)
    return 19;
  g_signal_emit_by_name (stylus, "up", right, 9.);
  if (gtk_spin_button_get_value (spin) != 45)
    return 20;
  set_value (soft, .5);
  g_signal_emit_by_name (stylus, "down", 7., 9.);
  if (gtk_spin_button_get_value (spin) != .5)
    return 21;
  g_signal_emit_by_name (stylus, "up", right + 10, 9.);
  if (gtk_spin_button_get_value (spin) != 30)
    return 22;
  g_object_unref (stylus);
  gtk_widget_grab_focus (track (soft));
  _send ("key Return");
  _wait ([&] { return gtk_widget_get_mapped (GTK_WIDGET (spin)); });
  _send ("key Left");
  gtk_test_widget_wait_for_draw (GTK_WIDGET (spin));
  gtk_box_remove (box, soft);

  graphene_rect_t bounds;
  if (!gtk_widget_compute_bounds (drop, GTK_WIDGET (window), &bounds))
    return 24;
  const int scale = gtk_widget_get_scale_factor (drop);
  _send ("search --onlyvisible --name ^dt-bauhaus$ mousemove --window %1 "
         + std::to_string (
             int ((bounds.origin.x + bounds.size.width * .5) * scale))
         + " "
         + std::to_string (
             int ((bounds.origin.y + bounds.size.height * .5) * scale))
         + " mousedown 1");
  _wait (
      [&]
        {
          auto *focus = gtk_root_get_focus (GTK_ROOT (window));
          return focus && gtk_widget_get_ancestor (focus, GTK_TYPE_POPOVER);
        });
  gtk_box_remove (box, drop);
  _send ("mouseup 1");

  for (bool muted : { false, true })
    {
      std::vector<int> applied;
      auto *choice
          = chooser ("mode", { { 0, "zero" }, { 1, "one" }, { 2, "two" } }, 0,
                     [&] (int id) { applied.push_back (id); });
      if (muted)
        mute_scrolling (choice);
      gtk_box_append (box, choice);
      gtk_test_widget_wait_for_draw (choice);
      auto *child = gtk_widget_get_first_child (choice);
      while (child && !GTK_IS_POPOVER (child))
        child = gtk_widget_get_next_sibling (child);
      if (!child)
        return 26;
      gtk_popover_popup (GTK_POPOVER (child));
      _wait ([&] { return gtk_widget_get_mapped (child); });
      _send ("key Down Down");
      _wait (
          [&]
            {
              return gtk_drop_down_get_selected (GTK_DROP_DOWN (choice)) == 2;
            });
      if (muted ? !applied.empty () : applied != std::vector{ 1, 2 })
        return 27;
      _send ("key Escape");
      _wait ([&] { return !gtk_widget_get_mapped (child); });
      if (muted && applied != std::vector{ 2 })
        return 28;
      gtk_box_remove (box, choice);
    }

  _chooser_keys (window, box);

  auto *peak = slider (
      "peak", { .min = 203, .max = 10000, .reset = 203, .logarithmic = true },
      203, {});
  gtk_box_append (box, peak);
  gtk_test_widget_wait_for_draw (track (peak));
  auto *peak_pen = _stylus (track (peak));
  const double peak_center = gtk_widget_get_width (track (peak)) / 2.;
  g_signal_emit_by_name (peak_pen, "down", peak_center, 9.);
  g_signal_emit_by_name (peak_pen, "up", peak_center, 9.);
  g_object_unref (peak_pen);
  // halfway along the three-decade scale
  if (gtk_spin_button_get_value (entry (peak))
      != std::round (203 + 9797 * (std::sqrt (1000.) - 1) / 999))
    return 25;
  gtk_widget_grab_focus (track (peak));
  _send ("key Return");
  _wait ([&] { return gtk_widget_get_mapped (GTK_WIDGET (entry (peak))); });
  _send ("key 4 0 6 Return");
  _wait ([&] { return gtk_spin_button_get_value (entry (peak)) == 406; });
  _send ("key Right");
  _wait ([&] { return gtk_spin_button_get_value (entry (peak)) == 419; });
  gtk_box_remove (box, peak);

  auto token = std::make_shared<int> ();
  std::weak_ptr<int> alive = token;
  set_change (field, [token, &phases] (drag_phase phase, double)
                { phases.push_back (phase); });
  token.reset ();
  g_signal_emit_by_name (pen, "down", 15., 9.);
  gtk_widget_queue_draw (track (field));
  gtk_window_destroy (window);
  g_signal_emit_by_name (pen, "motion", 22., 9.);
  g_signal_emit_by_name (pen, "up", 30., 9.);
  g_object_unref (pen);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  if (!alive.expired () || phases.back () != drag_phase::cancel)
    return 13;
}
