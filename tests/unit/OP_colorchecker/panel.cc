/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "ops/colorchecker/settings.h"
#include "runtime/analysis.h"
#include "session/chart/calibration.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <future>
#include <source_location>

using namespace dt;

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("timed out on line %u", site.line ());
}

static GtkWindow *
_chooser ()
{
  const auto windows = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      auto *w = GTK_WINDOW (g_list_model_get_item (windows, i));
      const bool match
          = gtk_widget_get_mapped (GTK_WIDGET (w))
            && !g_strcmp0 (gtk_window_get_title (w), "load chart calibration");
      g_object_unref (w);
      if (match)
        return w;
    }
  return nullptr;
}

static void
_send (const std::string &sequence)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + sequence).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", sequence.c_str ());
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const auto id = editor.prepare (defaults ("colorchecker")).value ();
  sample_receiver callback;
  std::function<void ()> cancel;
  GtkWidget *armed = nullptr;
  sample_extent extent{};
  int activations = 0;
  const auto arm = [&] (picker_control control, prepare_sample prepare)
    {
      if (control.id == id && control.space == measurement_space::lab)
        {
          if (editor.current ()->stack.empty ()
              || !editor.control (id)->enabled)
            g_error ("picker needs an enabled stage");
          if (control.grid != measurement_grid::native)
            g_error ("chart samples must use native pixels");
          ++activations;
          extent = control.extent;
          armed = control.button;
          cancel = control.canceled;
          callback = prepare ();
        }
    };
  {
    const auto panel = std::ranges::find (editor_panels (),
                                          std::string_view ("colorchecker"),
                                          &panel_definition::name);
    auto dormant = panel->build ({ .editor = editor,
                                   .actions = actions,
                                   .events = events,
                                   .facts = {},
                                   .pick_area = arm },
                                 id);
    auto content = gtk::hold (dormant.widget);
    auto *button = gtk_widget_get_next_sibling (dormant.primary);
    if (!editor.untouched ())
      return 44;
    g_signal_emit_by_name (button, "clicked");
    if (armed != button || !cancel || editor.revisions ().size () != 2)
      return 45;
    const auto enabled = editor.current ();
    callback ({ { { 40, 3, 4 }, {}, {} } });
    cancel ();
    if (editor.current () != enabled || editor.revisions ().size () != 2)
      return 46;
    dormant.unbind ();
    armed = nullptr;
  }
  if (field_panel ({ editor, actions, events, {} }, id, true).widget)
    return 30;
  const auto original = editor.current ();
  const auto values = [&] { return editor.current ()->stack.front ().params; };
  const auto patches
      = [&] { return values ().as<ops::colorchecker_settings> ().patches; };
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-colorchecker");
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                  GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (host));
  gtk_window_set_default_size (window, 320, 440);
  gtk_window_set_child (window, GTK_WIDGET (scroll));
  work_queue workers;
  const auto pixels = image_buffer::allocate (
      { 0, 0, 4, 4 }, { color_model::rgb, channel_role::alpha });
  const auto decoded = std::make_shared<const decoded_image> (
      cases::rgb_original (original->source, pixels));
  GtkWidget *offset;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {}, {}, arm, decoded, {},
                        { .cancel_pick =
                              [&] (GtkWidget *button)
                            {
                              if (button == armed)
                                armed = nullptr;
                            } },
                        &workers);
    gtk_window_present (window);
    if (!panels.focus (id))
      return 1;
    auto *choice = GTK_DROP_DOWN (panels.control (id));
    auto *row = gtk_widget_get_parent (GTK_WIDGET (choice));
    auto *pick = gtk_widget_get_next_sibling (GTK_WIDGET (choice));
    auto *add = gtk_widget_get_next_sibling (pick);
    auto *load = gtk_widget_get_next_sibling (add);
    auto *grid = gtk_widget_get_first_child (gtk_widget_get_parent (row));
    auto *controls = gtk_widget_get_next_sibling (row);
    auto *target = gtk_widget_get_next_sibling (controls);
    auto *status = gtk_widget_get_next_sibling (target);
    if (!GTK_IS_DRAWING_AREA (grid)
        || gtk_widget_get_next_sibling (grid) != row || !GTK_IS_BUTTON (add)
        || !GTK_IS_BUTTON (load) || !GTK_IS_LABEL (status)
        || gtk_widget_get_visible (status) || gtk_widget_is_sensitive (add)
        || g_strcmp0 (gtk_widget_get_tooltip_text (add), "add")
        || g_strcmp0 (gtk_widget_get_tooltip_text (load),
                      "load chart calibration"))
      return 31;
    gtk_test_accessible_assert_property (GTK_ACCESSIBLE (add),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL, "add");
    gtk_test_accessible_assert_property (GTK_ACCESSIBLE (load),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "load chart calibration");
    auto *mode = GTK_DROP_DOWN (target);
    auto *lightness = gtk_widget_get_first_child (controls);
    offset = gtk_widget_get_next_sibling (lightness);
    auto *b = gtk_widget_get_next_sibling (offset);
    auto *saturation = gtk_widget_get_next_sibling (b);
    if (!saturation || gtk_widget_get_next_sibling (saturation))
      return 32;
    const auto square_cells = [&] (int columns, int rows)
      {
        _wait (
            [&]
              {
                const auto width = gtk_widget_get_width (grid);
                return width > 0
                       && gtk_widget_get_height (grid)
                              == width * rows / columns;
              });
      };
    square_cells (6, 4);
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (choice), GTK_ACCESSIBLE_PROPERTY_LABEL, "patch");
    if (!gtk_widget_grab_focus (GTK_WIDGET (choice)))
      return 2;
    const auto send_at
        = [&] (GtkWidget *widget, double u, double v, const char *sequence)
      {
        graphene_rect_t bounds;
        if (!gtk_widget_compute_bounds (widget, GTK_WIDGET (window), &bounds))
          g_error ("missing control");
        const auto scale = gtk_widget_get_scale_factor (widget);
        const int x = scale * (bounds.origin.x + u * bounds.size.width);
        const int y = scale * (bounds.origin.y + v * bounds.size.height);
        _send ("search --onlyvisible --name ^dt-colorchecker$ windowfocus "
               "--sync mousemove "
               "--window %1 "
               + std::to_string (x) + " " + std::to_string (y) + " "
               + sequence);
      };
    const auto pointer = [&] (int col, int line, const char *sequence)
      { send_at (grid, (col + .5) / 6, (line + .5) / 4, sequence); };
    const auto activate = [&] (const char *sequence, sample_extent expected)
      {
        const auto count = activations;
        send_at (pick, .5, .5, sequence);
        _wait ([&] { return activations > count; });
        gtk_test_widget_wait_for_draw (pick);
        if (activations != count + 1 || extent != expected
            || editor.current () != original)
          g_error ("wrong picker mode for %s", sequence);
        cancel ();
      };
    activate ("click 1", sample_extent::point);
    activate ("keydown Control_L click 1 keyup Control_L",
              sample_extent::area);
    activate ("keydown Control_L mousedown 1 keyup Control_L mouseup 1",
              sample_extent::area);
    activate ("click 3", sample_extent::point);
    activate ("keydown Control_L click 3 keyup Control_L",
              sample_extent::area);
    activate ("keydown Control_L keydown Shift_L click 1 keyup Shift_L keyup "
              "Control_L",
              sample_extent::point);
    pointer (1, 0, "click 1");
    _wait ([&] { return gtk_drop_down_get_selected (choice) == 1; });
    if (editor.current () != original)
      return 3;
    auto expected = patches ();
    expected[1].reference[1] += 4.75f;
    auto *entry = bauhaus::entry (offset);
    gtk_editable_set_text (GTK_EDITABLE (entry), "4.75");
    gtk_spin_button_update (entry);
    const auto altered = editor.current ();
    gtk_drop_down_set_selected (choice, 0);
    if (gtk_spin_button_get_value (entry) != 0 || editor.dragging ())
      return 4;
    gtk_drop_down_set_selected (choice, 1);
    if (std::abs (gtk_spin_button_get_value (entry) - 4.75) > .00001
        || patches () != expected || editor.current () != altered
        || editor.revisions ().size () != 3)
      return 5;
    if (!image->document.save (store, events)
        || *document_session::open (store, version).editor.current ()
               != *altered)
      return 6;
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || editor.current () != original)
      return 7;
    actions.send (editor.id (), redo{});

    gtk_drop_down_set_selected (mode, 1);
    if (gtk_spin_button_get_value (entry) != expected[1].reference[1]
        || editor.current () != altered)
      return 8;
    gtk_spin_button_set_value (bauhaus::entry (saturation), 40.);
    auto color = patches ()[1].reference;
    if (std::abs (std::hypot (color[1], color[2]) - 40.f) > .0001f
        || color[0] != expected[1].source[0])
      return 9;
    actions.send (editor.id (), undo{});
    gtk_drop_down_set_selected (mode, 0);

    pointer (1, 0, "click --repeat 2 --delay 40 1");
    _wait ([&] { return *editor.current () == *original; });
    pointer (3, 0, "click 3");
    _wait ([&] { return patches ().size () == 23; });
    actions.send (editor.id (), undo{});
    if (*editor.current () != *original)
      return 10;

    g_signal_emit_by_name (pick, "clicked");
    if (!callback || !gtk_widget_get_visible (status))
      return 11;
    auto stale = callback;
    gtk_drop_down_set_selected (choice, 4);
    stale ({ { expected[2].source, {}, {} } });
    if (armed || gtk_drop_down_get_selected (choice) != 4
        || gtk_widget_get_visible (status))
      return 12;
    const auto sample = [&] (chart::lab reading)
      {
        g_signal_emit_by_name (pick, "clicked");
        callback ({ { reading, {}, {} } });
      };
    sample (expected[2].source);
    if (gtk_drop_down_get_selected (choice) != 2
        || *editor.current () != *original)
      return 13;
    constexpr chart::lab color_sample{ 40, -3, 4 };
    sample (color_sample);
    if (gtk_widget_is_sensitive (add))
      return 34;
    pointer (1, 1, "keydown Control_L click 1 keyup Control_L");
    _wait ([&] { return gtk_drop_down_get_selected (choice) == 7; });
    if (armed)
      return 40;
    sample (color_sample);
    pointer (2, 1,
             "keydown Control_L keydown Shift_L click 1 keyup Shift_L keyup "
             "Control_L");
    _wait ([&] { return gtk_drop_down_get_selected (choice) == 8; });
    if (armed || *editor.current () != *original)
      return 35;

    constexpr auto shift = "keydown Shift_L click 1 keyup Shift_L";
    sample (color_sample);
    pointer (2, 0, shift);
    _wait ([&] { return patches ()[2].source == color_sample; });
    if (patches ()[2].reference != color_sample)
      return 16;
    actions.send (editor.id (), undo{});

    pointer (5, 3, "click 3");
    _wait ([&] { return patches ().size () == 23; });
    gtk_drop_down_set_selected (choice, 2);
    gtk_spin_button_set_value (entry, 4.75);
    const auto edited = editor.current ();
    auto near = expected[2].source;
    for (auto &v : near)
      v += .0008f;
    const auto rejected = [&] (chart::lab reading, int col)
      {
        sample (reading);
        pointer (col, 0, shift);
        gtk_test_widget_wait_for_draw (grid);
        return !gtk_widget_is_sensitive (add) && editor.current () == edited;
      };
    if (!rejected (expected[2].source, 2) || !rejected (near, 3)
        || !rejected ({ 45, 0, 0 }, 4) || !rejected ({ 0, 2, 3 }, 5)
        || !rejected ({ 45, -.001f, 3 }, 0) || !rejected ({ 45, 2, .001f }, 1))
      return 14;
    actions.send (editor.id (), undo{});
    sample (color_sample);
    gtk_drop_down_set_selected (mode, 1);
    if (armed || gtk_widget_is_sensitive (add))
      return 41;
    gtk_drop_down_set_selected (mode, 0);
    sample (color_sample);
    if (!cancel || !gtk_widget_is_sensitive (add))
      return 42;
    cancel ();
    if (gtk_widget_get_visible (status) || gtk_widget_is_sensitive (add))
      return 43;
    sample (color_sample);
    if (!gtk_widget_grab_focus (add))
      return 33;
    _send ("search --onlyvisible --name ^dt-colorchecker$ "
           "windowfocus --sync key space");
    _wait ([&] { return patches ().size () == 24; });
    if (gtk_widget_get_visible (status)
        || patches ().back ().source != color_sample
        || gtk_drop_down_get_selected (choice) != 23)
      return 15;
    actions.send (editor.id (), undo{});
    actions.send (editor.id (), undo{});
    if (*editor.current () != *original)
      return 36;

    for (guint i = 1; i <= 8; ++i)
      {
        if (!cases::activate_preset (
                panels.menu (id),
                operation ("colorchecker").presets.at (i - 1).label)
            || values ()
                   != preset ("colorchecker",
                              operation ("colorchecker").presets.at (i - 1)))
          return 17;
      }
    auto reset = *original;
    reset.stack.front ().name
        = operation ("colorchecker").presets.at (7).label;
    if (!panels.reset (id) || *editor.current () != reset)
      return 18;

    actions.send (editor.id (), set_enabled{ id, false });
    const auto before_arm = editor.revisions ().size ();
    sample (color_sample);
    const auto reenabled = editor.current ();
    sample (expected[2].source);
    cancel ();
    if (!editor.control (id)->enabled || editor.current () != reenabled
        || editor.revisions ().size () != before_arm + 1)
      return 47;

    const auto file = paths.home / "calibration.csv";
    chart::calibration fitted{
      "sample", "daylight", patches (), { 0, 0, .5, .45, 1, 1 }
    };
    fitted.patches.push_back ({ "neutral", { 45, 0, 0 }, { 35, 2, 3 } });
    {
      std::ofstream output (file);
      chart::write_csv (output, fitted);
    }
    const auto open_chart = [&]
      {
        if (!gtk_widget_grab_focus (load))
          g_error ("could not focus chart loader");
        _send ("search --onlyvisible --name ^dt-colorchecker$ "
               "windowfocus --sync key space");
        _wait ([] { return _chooser (); });
      };
    gtk_test_widget_wait_for_draw (load);
    send_at (load, .5, .5, "click 1");
    _wait ([] { return _chooser (); });
    auto *dialog = _chooser ();
    gtk_test_widget_wait_for_draw (GTK_WIDGET (dialog));
    _send ("search --onlyvisible --name '^load chart calibration$' "
           "windowfocus --sync key ctrl+l");
    _wait ([&] { return GTK_IS_EDITABLE (gtk_window_get_focus (dialog)); });
    gtk_editable_set_text (GTK_EDITABLE (gtk_window_get_focus (dialog)),
                           file.c_str ());

    // GTK can dismiss the chooser while the chart is waiting for a worker
    std::promise<void> release;
    auto blocker = workers.submit ([gate = release.get_future ().share ()] (
                                       std::stop_token) { gate.wait (); });
    _send ("key Return");
    _wait ([] { return !_chooser (); });
    gtk_test_widget_wait_for_draw (load);
    if (editor.current () != reenabled)
      return 48;
    release.set_value ();
    blocker->get ();
    _wait ([&] { return patches ().size () == 25; });
    if (!gtk_widget_get_visible (status)
        || values ().get<std::vector<float>> ("patches")
               != ops::checker_values (fitted.patches))
      return 19;
    actions.send (editor.id (), undo{});
    if (editor.current () != reenabled)
      return 49;
    actions.send (editor.id (), redo{});
    square_cells (7, 7);
    if (!image->document.save (store, events)
        || *document_session::open (store, version).editor.current ()
               != *editor.current ())
      return 20;
    const auto loaded = editor.current ();
    sample (color_sample);
    if (!gtk_widget_is_sensitive (add))
      return 37;
    send_at (grid, 6.5 / 7, 4.5 / 7, shift);
    _wait ([&] { return patches ().size () == 26; });
    if (patches ().back ().source != color_sample
        || gtk_drop_down_get_selected (choice) != 25)
      return 38;
    actions.send (editor.id (), undo{});
    send_at (grid, 3.5 / 7, 3.5 / 7, "click 3");
    _wait ([&] { return patches ().size () == 24; });
    square_cells (6, 4);
    gtk_adjustment_set_value (gtk_scrolled_window_get_vadjustment (scroll), 0);
    gtk_test_widget_wait_for_draw (grid);
    for (int i = 23; i >= 0; --i)
      {
        pointer (i % 6, i / 6, "click 3");
        _wait ([&] { return patches ().size () == std::size_t (i); });
      }
    if (gtk_widget_get_sensitive (controls))
      return 22;
    sample ({ 0, 0, 0 });
    if (gtk_widget_is_sensitive (add))
      return 39;
    sample (color_sample);
    g_signal_emit_by_name (add, "clicked");
    if (!gtk_widget_get_sensitive (controls) || patches ().size () != 1
        || patches ()[0].source != color_sample)
      return 23;
    for (std::size_t i = 0; i <= fitted.patches.size (); ++i)
      actions.send (editor.id (), undo{});
    if (editor.current () != loaded)
      return 24;
    g_signal_emit_by_name (pick, "clicked");
    open_chart ();
    g_object_ref (offset);
  }
  _wait ([] { return !_chooser (); });
  const auto closed = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (offset), 37);
  g_object_unref (offset);
  callback ({ { { 80, 12, 21 }, {}, {} } });
  gtk_window_destroy (window);
  if (editor.current () != closed)
    return 21;
}
