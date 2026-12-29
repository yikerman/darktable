/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/gtk_x11.h"
#include "ui/bauhaus/controls.h"

namespace
{
using namespace dt;

void
send (const std::string &command)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + command).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", command.c_str ());
}

GtkWidget *
label_in (GtkWidget *widget)
{
  if (GTK_IS_LABEL (widget))
    return widget;
  for (auto *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *label = label_in (child))
      return label;
  return nullptr;
}

std::string
shown (GtkWidget *window)
{
  for (auto *child = gtk_widget_get_first_child (window); child;
       child = gtk_widget_get_next_sibling (child))
    if (gtk_widget_get_mapped (child)
        && std::string_view (gtk_widget_get_css_name (child)) == "tooltip")
      if (auto *label = label_in (child))
        return gtk_label_get_label (GTK_LABEL (label));
  return {};
}

void
expect (GtkWidget *window, std::string_view text)
{
  const auto timeout = text.empty () ? 800 : 2000;
  const auto end = g_get_monotonic_time () + timeout * G_TIME_SPAN_MILLISECOND;
  do
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      if (!text.empty () && shown (window) == text)
        return;
      g_usleep (1000);
    }
  while (g_get_monotonic_time () < end);
  const auto actual = shown (window);
  if (!text.empty () || !actual.empty ())
    g_error ("expected tooltip '%s', saw '%s'", std::string (text).c_str (),
             actual.c_str ());
}

void
move (GtkWidget *slider, double fraction, double above_track = 0)
{
  auto *track = bauhaus::track (slider);
  auto *root = GTK_WIDGET (gtk_widget_get_root (track));
  graphene_rect_t bounds;
  if (!gtk_widget_compute_bounds (track, root, &bounds))
    g_error ("missing slider bounds");
  const int scale = gtk_widget_get_scale_factor (track);
  const int x
      = (bounds.origin.x + 7 + (bounds.size.width - 14) * fraction) * scale;
  const auto height
      = gtk_widget_get_height (gtk_widget_get_prev_sibling (track));
  const auto offset
      = above_track ? -above_track * height : bounds.size.height / 2;
  const int y = (bounds.origin.y + offset) * scale;
  send ("search --onlyvisible --name ^dt-slider-hints$ mousemove --window %1 "
        + std::to_string (x) + " " + std::to_string (y));
}
}

int
main ()
{
  gtk_init ();
  g_log_set_writer_func (dt::cases::popup_log, nullptr, nullptr);
  auto *window = gtk_window_new ();
  gtk_window_set_decorated (GTK_WINDOW (window), false);
  gtk_window_set_title (GTK_WINDOW (window), "dt-slider-hints");
  gtk_window_set_default_size (GTK_WINDOW (window), 440, 420);
  auto *rows = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 8));
  gtk_window_set_child (GTK_WINDOW (window), GTK_WIDGET (rows));
  std::vector<drag_phase> phases;
  auto changed = [&] (drag_phase phase, double) { phases.push_back (phase); };
  auto *percent = bauhaus::slider (
      "threshold", { .max = 100, .digits = 2, .suffix = "%" }, 50, changed);
  gtk_widget_set_tooltip_markup (percent, "seuil <i>clair &amp; précis</i>");
  gtk_box_append (rows, percent);
  auto *log = bauhaus::slider (
      "peak",
      { .max = 999, .digits = 2, .suffix = " cd/m²", .logarithmic = true },
      100, changed);
  gtk_box_append (rows, log);
  auto *range = bauhaus::slider ("angle",
                                 { .min = -180,
                                   .max = 180,
                                   .digits = 1,
                                   .soft_min = -90,
                                   .soft_max = 90,
                                   .suffix = "°" },
                                 0, changed);
  gtk_widget_set_tooltip_text (range, "angle < 180° & > -180°");
  gtk_box_append (rows, range);

  gtk_window_present (GTK_WINDOW (window));
  gtk_test_widget_wait_for_draw (percent);
  send ("search --onlyvisible --name ^dt-slider-hints$ windowfocus --sync");
  move (percent, .25);
  expect (window, "seuil <i>clair &amp; précis</i>\n<b>25.00%</b>");
  move (percent, .75);
  expect (window, "seuil <i>clair &amp; précis</i>\n<b>75.00%</b>");
  move (percent, .25, .25);
  expect (window, "seuil <i>clair &amp; précis</i>\n<b>25.00%</b>");
  move (percent, .75, .75);
  expect (window, "seuil <i>clair &amp; précis</i>");
  send ("search --onlyvisible --name ^dt-slider-hints$ mousemove --window %1 "
        "100 300");
  expect (window, {});
  move (log, .5);
  expect (window, "<b>30.62 cd/m²</b>");
  move (log, .5, .75);
  expect (window, {});
  move (range, .25);
  expect (window, "angle &lt; 180° &amp; &gt; -180°\n<b>-45.0°</b>");
  move (range, .05);
  expect (window,
          "angle &lt; 180° &amp; &gt; -180°\n<b>-81.0°</b>\n\n"
          "right-click to type a specific value between <b>-180.0°</b> and "
          "<b>+180.0°</b>\nor hold ctrl+shift while dragging to ignore soft "
          "limits.");
  bauhaus::set_value (range, 150);
  move (range, .5);
  expect (window, "angle &lt; 180° &amp; &gt; -180°\n<b>+30.0°</b>");
  if (!phases.empty () || bauhaus::value (percent) != 50
      || bauhaus::value (log) != 100 || bauhaus::value (range) != 150)
    g_error ("hover changed a slider");

  gtk_box_remove (rows, range);
  expect (window, {});
  gtk_widget_grab_focus (bauhaus::track (log));
  send ("key Return");
  expect (window, {});
  auto *entry = GTK_WIDGET (bauhaus::entry (log));
  if (!gtk_widget_get_mapped (entry))
    g_error ("keyboard did not open the precision editor");
  send ("key Escape");
  expect (window, {});
  if (gtk_widget_get_mapped (entry) || bauhaus::value (log) != 100
      || phases != std::vector{ drag_phase::begin, drag_phase::cancel })
    g_error ("closing the precision editor changed the slider");
  gtk_window_destroy (GTK_WINDOW (window));
}
