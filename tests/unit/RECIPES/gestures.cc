/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/gtk_x11.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <format>
#include <fstream>

using namespace dt;
using cases::check;

namespace
{
void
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
  check (bool (ready ()), site);
}

GtkWidget *
_mapped (GtkWidget *w, const std::string &field)
{
  if (!gtk_widget_get_mapped (w))
    return nullptr;
  if (const auto *address = gtk::attached<field_address> (w);
      address && address->key == field)
    return w;
  for (auto *child = gtk_widget_get_first_child (w); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *control = _mapped (child, field))
      return control;
  return nullptr;
}

void
_gesture (GtkWidget *track)
{
  gtk_test_widget_wait_for_draw (track);
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (
      track, GTK_WIDGET (gtk_widget_get_root (track)), &bounds));
  const auto scale = gtk_widget_get_scale_factor (track);
  const auto replay
      = std::format ("xdotool search --onlyvisible --name ^dt-recipes$ "
                     "windowfocus --sync mousemove --window %1 {} {} keydown "
                     "Control_L click --repeat 2 --delay 80 1 keyup Control_L",
                     int ((bounds.origin.x + bounds.size.width / 2) * scale),
                     int ((bounds.origin.y + bounds.size.height / 2) * scale));
  int status;
  check (g_spawn_command_line_sync (replay.c_str (), nullptr, nullptr, &status,
                                    nullptr)
         && !status);
}

void
_test (catalog_store &store, edit_events &events, version_id version,
       bool match, std::string_view name)
{
  const bool custom = name == "exposure";
  const std::string field = custom ? "ev" : "strength";
  const float value = custom ? 1.75f : 83.f;
  auto params = defaults (name);
  const float initial = params.get (field);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  const instance_id id{ 1 };
  params.fields.at (field) = custom ? -.5f : 10.f;
  check (
      image->actions.send (editor.id (), add_instance{ { id, params, false } })
      == action_result::changed);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-recipes");
  gtk_window_set_default_size (window, 360, 430);
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    _wait ([&] { return gtk_widget_get_mapped (GTK_WIDGET (window)); });
    check (panels.focus (id));
    for (auto page : { panel_page::modules, panel_page::quick })
      {
        panels.show (page);
        _wait ([&] { return _mapped (GTK_WIDGET (host), field) != nullptr; });
        const auto before = editor.current ();
        _gesture (bauhaus::track (_mapped (GTK_WIDGET (host), field)));
        _wait (
            [&]
              { return !editor.dragging () && before != editor.current (); });
        const auto &item = editor.current ()->stack.front ();
        check (item.params.get (field) == (match ? value : initial));
        check (image->actions.send (editor.id (), undo{})
                   == action_result::changed
               && editor.current () == before);
      }
    check (panels.preset (id, "specific"));
    check (editor.current ()->stack.front ().enabled
           && editor.current ()->stack.front ().params.get (field) == value);
    check (image->actions.send (editor.id (), undo{}) == action_result::changed
           && !editor.current ()->stack.front ().enabled);
  }
  gtk_window_destroy (window);
}
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  catalog_store store (paths.database);
  edit_events events;
  const recipe_options rules{ .automatic = true,
                              .conditions = { { "model", "selected" } } };
  auto velvia = defaults ("velvia");
  velvia.fields.at ("strength") = 83.f;
  save_preset (store, "specific", { velvia, { "strength" } }, {}, rules);
  save_preset (store, "specific", { exposure_settings{ 1.75f }, { "ev" } }, {},
               rules);
  for (bool match : { true, false })
    {
      const auto path = paths.output / (match ? "match" : "other");
      std::ofstream (path) << match;
      const auto version = import_source (store, events, path);
      catalog_write tx (store);
      catalog_detail::write_source (
          tx, find_version (store, version)->source,
          { { "model", match ? "selected" : "other" } });
      tx.commit ();
      for (const auto *name : { "velvia", "exposure" })
        _test (store, events, version, match, name);
    }
}
