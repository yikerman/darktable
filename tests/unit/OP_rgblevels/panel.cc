/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rgblevels/settings.h"
#include "runtime/analysis.h"
#include "session/prepare_import.h"
#include "tests/unit/support/operations.h"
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
  picker_control control{};
  prepare_sample prepare;
  measurement_request request{};
  sample_extent extent{};
  int cancellations = 0;
  const panel_context context{ .editor = editor,
                               .actions = image->actions,
                               .events = events,
                               .facts = {},
                               .pick_area =
                                   [&] (auto wanted, auto pass)
                                 {
                                   control = std::move (wanted);
                                   prepare = std::move (pass);
                                 },
                               .sample =
                                   [&] (auto wanted, auto area, auto pass)
                                 {
                                   request = wanted;
                                   extent = area;
                                   receive = std::move (pass);
                                   return [&]
                                     {
                                       ++cancellations;
                                       std::exchange (receive, {}) (nullptr);
                                     };
                                 },
                               .cancel_pick =
                                   [&] (auto *button)
                                 {
                                   if (control.button == button)
                                     {
                                       control.canceled ();
                                       control = {};
                                       prepare = {};
                                     }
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
  receive (&result);
  p.levels[1] = { .25f, .5f, .75f };
  _check (get ().params == p && get ().enabled && receive
          && gtk_toggle_button_get_active (region));
  const auto adjusted = editor.current ();
  refresh (panel);

  const auto green = receive;
  gtk_notebook_set_current_page (tabs, 2);
  _check (receive && request.range == rgb_range_source::blue
          && gtk_toggle_button_get_active (region));
  const auto blue = receive;
  gtk_notebook_set_current_page (tabs, 1);
  _check (receive && request.range == rgb_range_source::green);
  const observation other{ request,
                           { color_model::rgb, channel_role::alpha },
                           {},
                           measured_range{ std::pair{ .125f, .625f } } };
  green (&other);
  blue (nullptr);
  _check (editor.current () == adjusted
          && gtk_toggle_button_get_active (region));
  receive (&other);
  auto second = p;
  second.levels[1] = { .125f, .375f, .625f };
  _check (get ().params == second && gtk_toggle_button_get_active (region));
  gtk_toggle_button_set_active (region, false);
  _check (!receive && cancellations == 3);
  _check (send (undo{}) == action_result::changed
          && editor.current () == adjusted);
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
  const auto pick = [&] (GtkWidget *button, float red)
    {
      g_signal_emit_by_name (button, "clicked");
      _check (prepare && control.button == button && control.id == id
              && control.extent == sample_extent::point
              && control.space == measurement_space::working
              && control.grid == measurement_grid::native && !control.paired);
      prepare () ({ .input = { { red, .45f, .7f }, {}, {} } });
    };
  for (const float red : { 1.3f, -.1f, .5f })
    {
      pick (point, red);
      _check (editor.current () == before && !get ().enabled);
    }
  gtk_toggle_button_set_active (region, true);
  for (const auto &empty :
       { measured_range{}, measured_range{ std::pair{ .25f, .25f } },
         measured_range{ std::pair{ 1.5f, 2.f } } })
    {
      const observation flat{
        request, { color_model::rgb, channel_role::alpha }, {}, empty
      };
      receive (&flat);
      _check (editor.current () == before && receive
              && gtk_toggle_button_get_active (region));
    }
  panel.focus (false);
  _check (!receive && !gtk_toggle_button_get_active (region));
  panel.focus (true);
  auto *whole = gtk_widget_get_prev_sibling (GTK_WIDGET (region));
  g_signal_emit_by_name (whole, "clicked");
  _check (receive && extent == sample_extent::whole
          && request.kind == measurement_kind::range);
  std::exchange (receive, {}) (nullptr);
  _check (!receive && editor.current () == before);
  cancellations = 0;
  _check (send (redo{}) == action_result::changed
          && editor.current () == adjusted);
  _check (image->document.save (store, events));
  _check (*document_session::open (store, images.front ()).editor.current ()
          == *adjusted);

  // off-graph handles remain part of the curve. a midpoint of .5
  // on [-.5,1.5] gives a linear transfer mapping zero to .25
  pick (gtk_widget_get_prev_sibling (point), -.5f);
  const auto black = editor.current ();
  pick (gtk_widget_get_next_sibling (point), 1.5f);
  const auto hdr = editor.current ();
  auto wide = p;
  wide.levels[1] = { -.5f, .5f, 1.5f };
  _check (get ().params == wide && send (undo{}) == action_result::changed
          && editor.current () == black
          && send (redo{}) == action_result::changed
          && editor.current () == hdr);
  refresh (panel);
  gtk_test_widget_wait_for_draw (panel.widget);
  _check (image->document.save (store, events));
  const auto reopened
      = document_session::open (store, images.front ()).editor.current ();
  _check (*reopened == *hdr);
  auto input = image_buffer::allocate (
      { 0, 0, 1, 1 }, { color_model::rgb, channel_role::alpha });
  for (int c = 0; c < 4; ++c)
    input (0, 0, c) = c == 3 ? 1 : 0;
  const auto rendered
      = cases::apply (present (find_instance (*reopened, id)).params, input,
                      backend::cpu, memory_budget{ 4096 });
  _check (rendered.pixels (0, 0, 1) == .25f);
  _check (send (undo{}) == action_result::changed
          && send (undo{}) == action_result::changed
          && editor.current () == adjusted);

  const auto values
      = std::make_shared<std::uint32_t[]> (scope_counts::bins * 4);
  values[4 * 38 + 1] = 29;
  const scope_counts scope{ 1, values };
  panel.input_histogram (&scope);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  panel.input_histogram (nullptr);

  pick (point, .375f);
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
