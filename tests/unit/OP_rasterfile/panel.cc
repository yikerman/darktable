/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rasterfile/settings.h"
#include "runtime/photo.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

#include <fstream>
#include <source_location>

using namespace dt;

namespace
{
using s = ops::rasterfile_settings;

void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto until = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < until)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("timed out at line %u", at.line ());
}

GtkWindow *
_chooser ()
{
  auto *windows = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      auto *w = GTK_WINDOW (g_list_model_get_item (windows, i));
      const bool match = gtk_widget_get_mapped (GTK_WIDGET (w))
                         && !g_strcmp0 (gtk_window_get_title (w),
                                        "select raster mask file");
      g_object_unref (w);
      if (match)
        return w;
    }
  return nullptr;
}

void
_key (const char *command)
{
  int status;
  if (!g_spawn_command_line_sync (command, nullptr, nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", command);
}

GtkWindow *
_open_chooser (GtkWidget *button)
{
  g_signal_emit_by_name (button, "clicked");
  _wait ([] { return _chooser (); });
  auto *window = _chooser ();
  // changing location during the initial folder load opens a GTK error dialog
  const auto loaded = [] (this const auto &self, GtkWidget *w) -> bool
    {
      if (GTK_IS_COLUMN_VIEW (w))
        {
          auto *model = gtk_column_view_get_model (GTK_COLUMN_VIEW (w));
          return model && g_list_model_get_n_items (G_LIST_MODEL (model)) >= 3;
        }
      for (auto *child = gtk_widget_get_first_child (w); child;
           child = gtk_widget_get_next_sibling (child))
        if (self (child))
          return true;
      return false;
    };
  _wait ([&] { return loaded (GTK_WIDGET (window)); });
  gtk_test_widget_wait_for_draw (GTK_WIDGET (window));
  return window;
}

GtkWindow *
_cancellable_chooser (GtkWidget *button)
{
  auto *window = _open_chooser (button);
  // GTK can still be updating the path bar after the first draw
  const auto settled = g_get_monotonic_time () + 250 * G_TIME_SPAN_MILLISECOND;
  _wait ([&] { return g_get_monotonic_time () >= settled; });
  return window;
}

void
_activate_chooser (GtkWindow *window)
{
  _key ("xdotool search --onlyvisible --name '^select raster mask file$' "
        "windowfocus --sync");
  _wait ([&] { return gtk_window_is_active (window); });
}

void
_choose (GtkWidget *button, const std::filesystem::path &file)
{
  auto *window = _open_chooser (button);
  _activate_chooser (window);
  _key ("xdotool key ctrl+l");
  _wait ([&] { return GTK_IS_EDITABLE (gtk_window_get_focus (window)); });
  gtk_editable_set_text (GTK_EDITABLE (gtk_window_get_focus (window)),
                         file.c_str ());
  _key ("xdotool key Return");
  _wait ([] { return !_chooser (); });
}

void
_mask (const std::filesystem::path &path, int width)
{
  std::ofstream file (path, std::ios::binary);
  file << "Pf\n" << width << " 16\n-1.0\n";
  for (int i = 0; i < width * 16; ++i)
    file.write ("\0\0\0\0", 4);
}
}

int
main ()
{
  cases::profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  const auto source = paths.output / "image.tif", one = paths.output / "a.pfm",
             two = paths.output / "b.pfm", bad = paths.output / "bad.png",
             outside = paths.home / "other.pfm";
  cases::write_chart (source);
  _mask (one, 15);
  _mask (two, 17);
  _mask (outside, 19);
  std::ofstream (bad) << "not png";
  const auto version = import_source (store, events, source);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &doc = image->document;
  constexpr instance_id id{ 1 };
  const auto send = [&] (edit_command command)
    {
      if (image->actions.send (doc.editor.id (), std::move (command))
          != action_result::changed)
        g_error ("expected a change");
    };
  send (add_default{ { id, s{}, false } });
  const auto read = [&]
    { return find_instance (*doc.editor.current (), id)->params.as<s> (); };
  const auto config = paths.config / "preferences.ini";
  constexpr auto group = "plugins/darkroom/segments";
  {
    settings_store settings (config);
    settings.set_text (group, "def_path", paths.output.string ());
    settings.save ();
  }
  settings_store settings (config);
  auto *host = GTK_WINDOW (gtk_window_new ());
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_title (host, "dt-rasterfile");
  gtk_window_set_child (host, GTK_WIDGET (box));
  gtk_window_set_default_size (host, 320, 420);
  gtk_window_present (host);
  auto canvas = gtk::hold (
      image_canvas ("image", std::make_shared<render_view> (doc.editor.id (),
                                                            view_id{ 1 })));
  gtk::owned<GtkWidget> retained;
  {
    auto original = std::make_shared<decoded_image> (
        decode_original (*doc.editor.current (), doc.resources));
    panel_stack stack (
        box, store, image, events, {}, 0, editor_panels (), {}, {}, {},
        original, [&] (canvas_tool tool)
          { return claim_canvas (canvas.get (), std::move (tool)); },
        { .preferences = &settings }, &workers);
    if (!stack.focus (id) || stack.focused () != id)
      return 1;
    auto *mode = stack.field (id, "mode");
    auto *row = gtk_widget_get_next_sibling (mode);
    auto *button = gtk_widget_get_first_child (row);
    auto *vectorize = gtk_widget_get_next_sibling (row);
    auto *notice = gtk_widget_get_next_sibling (vectorize);
    auto label = [&]
      {
        return std::string (
            gtk_label_get_text (GTK_LABEL (gtk_widget_get_last_child (row))));
      };
    retained = gtk::hold (button);
    gtk_test_widget_wait_for_draw (button);
    _key ("xdotool search --onlyvisible --name '^dt-rasterfile$' windowfocus "
          "--sync");
    gtk_widget_grab_focus (button);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (mode), 1);
    if (!find_instance (*doc.editor.current (), id)->enabled)
      return 15;
    const auto canvas_view = [&]
      {
        render_options options{};
        adjust_view (canvas.get (), options);
        return options.view;
      };
    _wait ([&] { return canvas_view ().has_value (); });
    if (const auto view = canvas_view ();
        view->id != id || !view->monitor_codes)
      return 16;
    gtk_window_set_focus (host, nullptr);
    _wait ([&] { return !canvas_view (); });
    gtk_widget_grab_focus (button);
    _wait ([&] { return canvas_view ().has_value (); });
    if (label () != "no mask imported" || gtk_widget_get_sensitive (vectorize)
        || g_list_model_get_n_items (
               gtk_drop_down_get_model (GTK_DROP_DOWN (mode)))
               != 7)
      return 2;
    for (unsigned i = 1; i < 7; ++i)
      {
        gtk_drop_down_set_selected (GTK_DROP_DOWN (mode), i);
        if (read ().mode != s::channels (i))
          return 3;
      }
    _choose (button, one);
    _wait ([&] { return read ().source && label ().ends_with (", 15 x 16"); });
    const auto first = doc.editor.current ();
    const auto old = label ();
    if (!gtk_widget_get_sensitive (vectorize))
      return 4;
    gtk_window_close (_cancellable_chooser (button));
    _wait ([] { return !_chooser (); });
    if (doc.editor.current () != first || label () != old)
      return 5;
    _activate_chooser (_cancellable_chooser (button));
    _key ("xdotool key Escape");
    _wait ([] { return !_chooser (); });
    if (doc.editor.current () != first || label () != old)
      return 17;
    _choose (button, bad);
    _wait ([&] { return gtk_widget_get_visible (notice); });
    if (doc.editor.current () != first || label () != old)
      return 6;
    _choose (button, two);
    _wait (
        [&]
          { return read ().width == 17 && label ().ends_with (", 17 x 16"); });
    const auto second = doc.editor.current ();
    send (undo{});
    if (doc.editor.current () != first || label () != old)
      return 7;
    send (redo{});
    g_signal_emit_by_name (vectorize, "clicked");
    _wait ([&] { return doc.editor.current ()->masks.size () == 1; });
    const auto &part = doc.editor.current ()->masks.begin ()->second;
    if (part.producer != id || !std::get<stroke> (part.value).closed)
      return 8;
    send (undo{});
    if (doc.editor.current () != second)
      return 9;
    settings.set_text (group, "editable", "1");
    _choose (button, outside);
    _wait ([&] { return gtk_widget_get_visible (notice); });
    if (doc.editor.current () != second)
      return 10;
    _choose (button, one);
    _wait ([&] { return label () == "folder: a.pfm"; });
    if (read ().file != "a.pfm"
        || read ().source != present (pinned_asset::read (one)).id ())
      return 11;
    if (!stack.reset (id) || read () != s{} || label () != "no mask imported"
        || gtk_widget_get_sensitive (vectorize))
      return 12;
    send (undo{});
    if (label () != "folder: a.pfm")
      return 13;
    _cancellable_chooser (button);
  }
  _wait ([] { return !_chooser (); });
  auto before = doc.editor.current ();
  g_signal_emit_by_name (retained.get (), "clicked");
  workers.drain ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  render_options options{};
  adjust_view (canvas.get (), options);
  gtk_window_destroy (host);
  return !options.view && !_chooser () && before == doc.editor.current () ? 0
                                                                          : 14;
}
