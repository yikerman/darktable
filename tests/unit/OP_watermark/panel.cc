/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/variables.h"
#include "ops/watermark/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <fstream>

using namespace dt;
using cases::check;
using ops::watermark_settings;

namespace
{
void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 8 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  check (ready (), at);
}

GtkWindow *
_dialog (GtkWindow *parent)
{
  auto *list = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (list); ++i)
    {
      auto *w = GTK_WINDOW (g_list_model_get_item (list, i));
      const bool match = gtk_window_get_transient_for (w) == parent
                         && gtk_widget_get_mapped (GTK_WIDGET (w));
      g_object_unref (w);
      if (match)
        return w;
    }
  return nullptr;
}

void
_choose_font (GtkWindow *parent, GtkWidget *button, bool accept)
{
  g_signal_emit_by_name (button, "clicked");
  _wait ([&] { return _dialog (parent); });
  auto *window = _dialog (parent);
  g_object_set (window, "font", accept ? "Sans Bold 12" : "Serif Italic 16",
                nullptr);
  gtk_test_widget_wait_for_draw (GTK_WIDGET (window));
  auto *ok = gtk_window_get_default_widget (window);
  auto *action = accept ? ok : gtk_widget_get_prev_sibling (ok);
  check (GTK_IS_BUTTON (action));
  _wait ([&] { return gtk_widget_is_sensitive (action); });
  gtk_widget_activate (action);
  _wait ([&] { return !_dialog (parent); });
}
}

int
main ()
{
  const cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.watermark",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  check (apply_theme (gdk_display_get_default (),
                      { .colors = palette::dark, .icons = true })
             .empty ());
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const auto path = paths.output / "chart.tif";
  cases::write_chart (path);
  const auto folder = paths.config / "darktable" / "watermarks";
  std::filesystem::create_directories (folder);
  std::ofstream (folder / "z.svg")
      << R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="6" height="4"><rect width="6" height="4" fill="$(TITLE)"/></svg>)svg";
  std::ofstream (folder / "ignore.jpg") << "ignored";
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto selected = import_source (store, events, path);
  auto *window = open_window (app, "watermark");
  gtk_window_set_default_size (window, 700, 700);
  gtk_window_present (window);
  gtk::owned<GtkWidget> stale;
  watermark_settings saved;
  {
    darkroom room (app, store, events, workers, window);
    check (room.open (selected));
    _wait ([&] { return !room.busy (); });
    check (room.add_operation ("watermark"));
    auto &doc = room.current ()->document;
    auto &editor = doc.editor;
    const auto id = editor.current ()->stack.back ().id;
    const auto read = [&]
      {
        return present (find_instance (*editor.current (), id))
            .params.as<watermark_settings> ();
      };
    auto *panels = room.panels ();
    check (panels->focus (id));
    auto *opacity = panels->field (id, "opacity");
    auto *grid = GTK_GRID (gtk_widget_get_prev_sibling (opacity));
    auto *marker = GTK_DROP_DOWN (gtk_grid_get_child_at (grid, 1, 0));
    auto *text = GTK_EDITABLE (gtk_grid_get_child_at (grid, 1, 1));
    auto *font = gtk_grid_get_child_at (grid, 1, 2);
    auto *color = GTK_COLOR_DIALOG_BUTTON (gtk_grid_get_child_at (grid, 1, 3));
    auto *picker = gtk_grid_get_child_at (grid, 2, 3);
    auto *base = panels->field (id, "scale_base"),
         *img = panels->field (id, "scale_img"),
         *svg = panels->field (id, "scale_svg");
    auto *alignment = GTK_GRID (gtk_widget_get_next_sibling (svg));
    const auto entries = [&]
      { return g_list_model_get_n_items (gtk_drop_down_get_model (marker)); };
    _wait ([&] { return entries () == 8 && gtk_widget_get_mapped (font); });
    check (read () == watermark_settings{}
           && gtk_drop_down_get_selected (marker) == 0);
    gtk_drop_down_set_selected (marker, 6);
    check (read ().filename == "simple-text.svg"
           && gtk_widget_is_sensitive (font));
    check (gtk_widget_grab_focus (GTK_WIDGET (text)));
    gtk_editable_set_text (text, "© $(exif.mod!");
    gtk_editable_set_position (text, 12);
    const auto complete = [&] (const char *expected)
      {
        int status;
        check (g_spawn_command_line_sync (
                   "xdotool search --onlyvisible --name '^watermark$' "
                   "windowfocus --sync key Down Return",
                   nullptr, nullptr, &status, nullptr)
               && !status);
        _wait ([&] { return read ().text == expected; });
      };
    complete ("© $(EXIF.MODEL)!");
    gtk_editable_set_text (text, "$(Xmp.dc.ti");
    gtk_editable_set_position (text, -1);
    complete ("$(Xmp.dc.title)");
    gtk_editable_set_text (text, "Example");
    for (int i = 0; i < 9; ++i)
      {
        auto *toggle = gtk_grid_get_child_at (alignment, 1 + i % 3, i / 3);
        g_signal_emit_by_name (toggle, "clicked");
        check (read ().alignment == i
               && gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (toggle)));
      }
    _choose_font (window, font, true);
    _wait ([&] { return read ().font != "DejaVu Sans 10"; });
    const auto accepted = read ();
    check (accepted.text == "Example" && accepted.alignment == 8
           && accepted.font.contains ("Bold"));
    const auto before = editor.current ();
    _choose_font (window, font, false);
    check (editor.current () == before && read () == accepted);
    room.history (false);
    check (read ().font == "DejaVu Sans 10" && read ().alignment == 8);
    room.history (true);
    check (read () == accepted);
    const GdkRGBA ink{ .1f, .5f, .9f, 1 };
    gtk_color_dialog_button_set_rgba (color, &ink);
    check (read ().color == std::array{ .1f, .5f, .9f });
    for (unsigned i = 0; i < 5; ++i)
      {
        gtk_drop_down_set_selected (GTK_DROP_DOWN (base), i);
        check (unsigned (read ().scale_base) == i
               && gtk_widget_get_visible (img) == (i == 4)
               && gtk_widget_get_visible (svg) == (i == 4));
      }
    gtk_drop_down_set_selected (GTK_DROP_DOWN (img), 1);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (svg), 1);
    gtk_spin_button_set_value (bauhaus::entry (opacity), 42);
    gtk_spin_button_set_value (bauhaus::entry (panels->field (id, "scale")),
                               175);
    gtk_spin_button_set_value (bauhaus::entry (panels->field (id, "rotate")),
                               25);
    gtk_spin_button_set_value (bauhaus::entry (panels->field (id, "xoffset")),
                               -.123);
    gtk_spin_button_set_value (bauhaus::entry (panels->field (id, "yoffset")),
                               .125);
    check (read ().opacity == 42 && read ().scale == 175
           && read ().rotate == -25 && read ().xoffset == -.123f
           && read ().yoffset == .125f);
    std::ofstream (folder / "zz.PNG") << "unreadable";
    g_signal_emit_by_name (gtk_grid_get_child_at (grid, 2, 0), "clicked");
    _wait ([&] { return entries () == 9; });
    gtk_drop_down_set_selected (marker, 8);
    _wait ([&] { return read ().filename == "zz.PNG"; });
    for (auto *w : { GTK_WIDGET (text), font, GTK_WIDGET (color), picker })
      check (!gtk_widget_is_sensitive (w));
    gtk_drop_down_set_selected (marker, 7);
    _wait ([&] { return read ().filename == "z.svg"; });
    saved = read ();
    check (saved.artwork && doc.resources.assets.contains (*saved.artwork));
    std::filesystem::remove (folder / "z.svg");
    save_preset (
        store, "signature",
        { saved,
          { "filename", "artwork", "font", "text", "alignment", "color" } },
        doc.resources);
    check (panels->reset (id) && read () == watermark_settings{});
    check (panels->preset (id, "signature"));
    _wait ([&] { return read ().artwork == saved.artwork; });
    check (read ().font == saved.font && read ().alignment == 8
           && read ().text == "Example");
    saved = read ();
    stale = gtk::hold (GTK_WIDGET (text));
    change_facts (store, events, std::array{ selected },
                  { .metadata = { { "title", "red" } } });
    _wait ([&] { return !room.busy (); });
    const auto current = room.view ()->accepted ();
    check (current && current->request->options.variables
           && current->request->options.variables->metadata.at ("title")
                  == "red");
    _wait (
        [&]
          {
            return *document_session::open (store, selected).editor.current ()
                   == *editor.current ();
          });
  }
  {
    darkroom room (app, store, events, workers, window);
    check (room.open (selected));
    _wait ([&] { return !room.busy (); });
    const auto root = room.current ()->document.editor.current ();
    const auto &item = root->stack.back ();
    check (item.params == operation_values (saved)
           && room.panels ()->focus (item.id));
    gtk_editable_set_text (GTK_EDITABLE (stale.get ()), "stale");
    check (room.current ()->document.editor.current () == root);
  }
  stale.reset ();
  auto image = std::make_shared<bound_image> (store, selected, events);
  auto &editor = image->document.editor;
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *overlay = gtk_overlay_new ();
  gtk_overlay_set_child (GTK_OVERLAY (overlay), GTK_WIDGET (box));
  gtk_window_set_child (window, overlay);
  std::function<void (std::array<float, 3>)> sample;
  {
    const auto id = editor.current ()->stack.back ().id;
    panel_stack panels (box, store, image, events, {}, 0, editor_panels (), {},
                        [&] (instance_id target, auto receive)
                          {
                            check (target == id);
                            sample = std::move (receive);
                          });
    check (panels.focus (id));
    auto *grid = GTK_GRID (
        gtk_widget_get_prev_sibling (panels.field (id, "opacity")));
    auto *picker = gtk_grid_get_child_at (grid, 2, 3);
    g_signal_emit_by_name (picker, "clicked");
    sample ({ .25f, .75f, .5f });
    check (
        editor.current ()->stack.back ().params.as<watermark_settings> ().color
        == std::array{ .25f, .75f, .5f });
    g_signal_emit_by_name (picker, "clicked");
  }
  const auto retained = editor.current ();
  sample ({ 1, 0, 0 });
  check (editor.current () == retained);
  gtk_window_destroy (window);
  workers.drain ();
  g_object_unref (app);
}
