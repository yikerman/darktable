/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rgblevels/settings.h"
#include "runtime/analysis.h"
#include "session/prepare_import.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/modulegroups.hpp"

#include <algorithm>
#include <fstream>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("rgb levels panel failed at %u", at.line ());
}

static GtkWidget *
_find (GtkWidget *w, const auto &predicate)
{
  if (predicate (w))
    return w;
  for (auto *child = gtk_widget_get_first_child (w); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *found = _find (child, predicate))
      return found;
  return nullptr;
}

int
main ()
{
  const cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto file = paths.output / "levels.ppm";
  {
    std::ofstream output (file, std::ios::binary);
    output << "P6\n2 2\n255\n";
    constexpr char bytes[]
        = { 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120 };
    output.write (bytes, sizeof (bytes));
  }
  const auto images
      = import_photos (store, events, std::array{ prepare_import (file) });
  auto image = std::make_shared<bound_image> (store, images.front (), events);
  auto &editor = image->document.editor;
  const auto send = [&] (edit_command change)
    { return image->actions.send (editor.id (), std::move (change)); };
  constexpr instance_id id{ 120 };
  rgblevels_settings p;
  p.mode = levels_mode::independent;
  _check (send (add_default{ instance{ id, p, false } })
          == action_result::changed);
  const auto get
      = [&] { return present (find_instance (*editor.current (), id)); };
  const auto before = editor.current ();
  const auto refresh
      = [&] (const panel_content &panel) { panel.refresh (get ()); };

  observation_receiver receive;
  measurement_request request{};
  sample_extent extent{};
  int cancellations = 0;
  const panel_context context{ .editor = editor,
                               .actions = image->actions,
                               .events = events,
                               .facts = {},
                               .sample
                               = [&] (auto wanted, auto area, auto pass)
                                 {
                                   request = wanted;
                                   extent = area;
                                   receive = std::move (pass);
                                   return [&]
                                     {
                                       ++cancellations;
                                       std::exchange (receive, {}) (nullptr);
                                     };
                                 } };
  const auto definitions = editor_panels ();
  const auto definition = std::ranges::find (
      definitions, std::string_view ("rgblevels"), &panel_definition::name);
  _check (definition != definitions.end ());
  auto panel = definition->build (context, id);
  const auto window = gtk::hold (gtk_window_new ());
  gtk_window_set_child (GTK_WINDOW (window.get ()), panel.widget);
  gtk_window_present (GTK_WINDOW (window.get ()));
  auto *tabs = GTK_NOTEBOOK (
      _find (panel.widget, [] (auto *w) { return GTK_IS_NOTEBOOK (w); }));
  auto *region = GTK_TOGGLE_BUTTON (_find (
      panel.widget,
      [] (auto *w)
        {
          return GTK_IS_TOGGLE_BUTTON (w) && GTK_IS_BUTTON (w)
                 && g_strcmp0 (gtk_button_get_icon_name (GTK_BUTTON (w)),
                               "color-select-symbolic")
                        == 0;
        }));
  _check (tabs && region && gtk_widget_get_visible (GTK_WIDGET (tabs)));
  gtk_notebook_set_current_page (tabs, 1);
  gtk_toggle_button_set_active (region, true);
  _check (receive && extent == sample_extent::area && request.through == id
          && request.range == rgb_range_source::green && request.before);
  _check (editor.current () == before && !get ().enabled);
  const observation result{ request,
                            { color_model::rgb, channel_role::alpha },
                            {},
                            measured_range{ std::pair{ .25f, .75f } } };
  std::exchange (receive, {}) (&result);
  p.levels[1] = { .25f, .5f, .75f };
  _check (get ().params == p && get ().enabled
          && !gtk_toggle_button_get_active (region));
  const auto adjusted = editor.current ();
  refresh (panel);
  _check (send (undo{}) == action_result::changed
          && editor.current () == before);
  _check (!get ().enabled);
  auto *point
      = _find (panel.widget,
               [] (auto *w)
                 {
                   return g_strcmp0 (gtk_widget_get_tooltip_text (w),
                                     "pick medium gray point from image")
                          == 0;
                 });
  _check (point);
  for (const float red : { 1.3f, -.1f, .5f })
    {
      g_signal_emit_by_name (point, "clicked");
      _check (bool (receive));
      const observation rejected{ request,
                                  { color_model::rgb, channel_role::alpha },
                                  {},
                                  picker_values{
                                      { red, .45f, .7f }, {}, {} } };
      std::exchange (receive, {}) (&rejected);
      _check (editor.current () == before && !get ().enabled);
    }
  _check (send (redo{}) == action_result::changed
          && editor.current () == adjusted);
  _check (image->document.save (store, events));
  _check (*document_session::open (store, images.front ()).editor.current ()
          == *adjusted);

  const auto values
      = std::make_shared<std::uint32_t[]> (scope_counts::bins * 4);
  values[4 * 38 + 1] = 29;
  const scope_counts scope{ 1, values };
  panel.input_histogram (&scope);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  panel.input_histogram (nullptr);

  g_signal_emit_by_name (point, "clicked");
  _check (receive && extent == sample_extent::point
          && request.kind == measurement_kind::picker);
  const observation sampled{ request,
                             { color_model::rgb, channel_role::alpha },
                             {},
                             picker_values{ { .375f, .45f, .7f }, {}, {} } };
  std::exchange (receive, {}) (&sampled);
  p.levels[1][1] = .375f;
  _check (get ().params == p);

  save_preset (store, "green levels", { p, { "mode", "green" } });
  gtk_toggle_button_set_active (region, true);
  _check (bool (receive));
  const auto late = receive;
  _check (send (replace_settings{ id, rgblevels_settings{} })
          == action_result::changed);
  refresh (panel);
  _check (cancellations == 1 && !gtk_widget_get_visible (GTK_WIDGET (tabs))
          && !gtk_toggle_button_get_active (region));
  late (&result);
  _check (get ().params == rgblevels_settings{});
  gtk_toggle_button_set_active (region, true);
  _check (bool (receive));
  const auto unchanged = editor.current ();
  panel.reset ();
  _check (cancellations == 2 && editor.current () == unchanged
          && !gtk_toggle_button_get_active (region));
  const auto authored = load_preset (store, "rgblevels", "green levels");
  const auto restored = apply_preset (*editor.current (), id, authored);
  _check (restored
          && send (replace_settings{
                 id, present (find_instance (**restored, id)).params })
                 == action_result::changed);
  refresh (panel);
  _check (get ().params == p && gtk_widget_get_visible (GTK_WIDGET (tabs))
          && gtk_notebook_get_current_page (tabs) == 0);
  gtk_toggle_button_set_active (region, true);
  _check (bool (receive));
  const auto unbound = receive;
  panel.unbind ();
  _check (cancellations == 3);
  unbound (&result);
  panel.input_histogram (&scope);
  _check (get ().params == p);
  gtk_window_destroy (GTK_WINDOW (window.get ()));
}
