/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <glib/gi18n.h>
#include <source_location>

using namespace dt;

static void
_send (const std::string &input)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + input).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", input.c_str ());
}

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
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

static void
_check_menu (panel_stack &panels, instance_id id, guint index,
             const char *caption)
{
  auto *popup = panels.menu (id);
  auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (popup));
  g_autofree char *label = nullptr;
  if (!g_menu_model_get_item_attribute (model, index, G_MENU_ATTRIBUTE_LABEL,
                                        "s", &label)
      || std::string_view (label) != caption
      || !gtk_widget_activate_action (GTK_WIDGET (popup), "prompt.activate",
                                      "u", index))
    g_error ("missing preset %s", caption);
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  g_log_set_writer_func (dt::cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "source";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{ 1 };
  const auto values = [&] { return editor.current ()->stack.front ().params; };
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_decorated (window, false);
  gtk_window_set_title (window, "dt-metadata");
  gtk_window_set_default_size (window, 220, 440);
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  auto start = defaults ("colorize");
  start.fields.at ("hue") = .1234567f;
  start.fields.at ("saturation") = .8765432f;
  actions.send (editor.id (), add_instance{ { id, start } });
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    panels.focus (id);
    auto *slider = panels.control (id);
    auto *track = bauhaus::track (slider);
    auto *sat = gtk_widget_get_next_sibling (slider);
    gtk_test_widget_wait_for_draw (track);
    _send ("search --onlyvisible --name ^dt-metadata$ windowfocus --sync");
    _wait ([&] { return gtk_window_is_active (window); });
    const auto typed = [&] (GtkWidget *field, const std::string &keys)
      {
        if (!gtk_widget_grab_focus (bauhaus::track (field)))
          g_error ("no focus");
        _send ("key Return");
        _wait ([&] { return editor.dragging ().has_value (); });
        _send ("key " + keys);
        _wait ([&] { return !editor.dragging (); });
      };
    typed (slider, "3 Escape");
    if (values () != start)
      return 1;
    auto expected = start;
    typed (slider, "1 2 3 comma 2 5 Return");
    expected.fields.at ("hue") = float (123.25 / 360.);
    if (values () != expected)
      return 2;
    typed (sat, "7 8 Return");
    expected.fields.at ("saturation") = .78f;
    if (values () != expected || !image->document.save (store, events)
        || *document_session::open (store, version).editor.current ()
               != *editor.current ())
      return 3;
    typed (slider, "9 0 0 Return");
    if (values ().get ("hue") != 1)
      return 4;
    const operation_shortcut key{ GDK_KEY_h,  GDK_ALT_MASK, id,
                                  "colorize", "hue",        1 };
    if (!activate_shortcut ({ &key, 1 }, key.key, key.modifiers, editor,
                            actions)
        || values ().get ("hue") != float (5. / 360))
      return 5;
    const auto before = editor.current ();
    graphene_rect_t r;
    if (!gtk_widget_compute_bounds (track, GTK_WIDGET (window), &r))
      return 6;
    const int scale = gtk_widget_get_scale_factor (track);
    const int x = scale * (r.origin.x + r.size.width / 2);
    const int y = scale * (r.origin.y + r.size.height / 2);
    _send (std::format (
        "search --onlyvisible --name ^dt-metadata$ mousemove --window %1 {} "
        "{} mousedown 1 mousemove_relative 30 0 mouseup 1",
        x - 30, y));
    _wait ([&] { return !editor.dragging () && editor.current () != before; });
    if (std::abs (values ().get ("hue") - .5f) > .005
        || actions.send (editor.id (), undo{}) != action_result::changed
        || before != editor.current ())
      return 7;
  }
  const auto soft = field_limits (slider_spec ("bilateral", "red"));
  const bauhaus::limits coarse{ 0, 1, 0, 0, 1 };
  if (soft.increment (soft.soft_min, soft.soft_max) != .001
      || coarse.stepped (0, 1, 0, 1) != .1)
    return 8;

  {
    auto endpoint = defaults ("sigmoid");
    endpoint.fields.at ("black") = .15f;
    actions.send (editor.id (), delete_instance{ id });
    actions.send (editor.id (), add_instance{ { id, endpoint } });
    auto panel = field_panel ({ editor, actions, events, {} }, id);
    auto hold = gtk::hold (panel.widget);
    auto *black = field_control (panel, "black");
    auto *spin = bauhaus::entry (black);
    if (gtk_spin_button_get_value (spin) != 15 || values () != endpoint)
      return 13;
    bauhaus::reset (black);
    if (values () != defaults ("sigmoid"))
      return 14;
    actions.send (editor.id (), undo{});
    panel.refresh (editor.current ()->stack.front ());
    if (gtk_spin_button_get_value (spin) != 15 || values () != endpoint)
      return 15;
    panel.unbind ();
  }

  auto custom = defaults ("lowpass");
  custom.fields.at ("radius") = 77.f;
  save_preset (store, "local contrast mask", { custom, { "radius" } });
  gtk::owned<GtkPopover> stale;
  for (const auto *name : { "splittoning", "lowpass" })
    {
      actions.send (editor.id (), delete_instance{ id });
      actions.send (editor.id (), add_instance{ { id, defaults (name) } });
      panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                          {});
      panels.focus (id);
      gtk_test_widget_wait_for_draw (panels.control (id));
      const auto before = editor.current ();
      auto presets = operation (name).presets;
      std::ranges::stable_sort (presets,
                                [] (const auto &a, const auto &b)
                                  {
                                    g_autofree char *left
                                        = g_utf8_casefold (_ (a.label), -1);
                                    g_autofree char *right
                                        = g_utf8_casefold (_ (b.label), -1);
                                    return g_utf8_collate (left, right) < 0;
                                  });
      for (guint index = 0; index < presets.size (); ++index)
        {
          const auto &p = presets[index];
          _check_menu (panels, id, 1 + index,
                       name == std::string_view ("lowpass")
                           ? "local contrast mask (built-in)"
                           : _ (p.label));
          if (values () != preset (name, p)
              || actions.send (editor.id (), undo{}) != action_result::changed
              || editor.current () != before)
            return 9;
        }
      if (name == std::string_view ("lowpass"))
        {
          _check_menu (panels, id, 2, "local contrast mask");
          if (values () != custom)
            return 10;
          const operation_shortcut hidden{ GDK_KEY_o, GDK_ALT_MASK, id,
                                           "lowpass", "order",      1 };
          if (activate_shortcut ({ &hidden, 1 }, hidden.key, hidden.modifiers,
                                 editor, actions))
            return 11;
          stale = gtk::hold (panels.menu (id));
        }
    }
  gtk_widget_activate_action (GTK_WIDGET (stale.get ()), "prompt.activate",
                              "u", 1u);
  if (values () != custom)
    return 12;
  gtk_window_destroy (window);
}
